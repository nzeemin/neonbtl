/*  This file is part of NEONBTL.
    NEONBTL is free software: you can redistribute it and/or modify it under the terms
of the GNU Lesser General Public License as published by the Free Software Foundation,
either version 3 of the License, or (at your option) any later version.
    NEONBTL is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
See the GNU Lesser General Public License for more details.
    You should have received a copy of the GNU Lesser General Public License along with
NEONBTL. If not, see <http://www.gnu.org/licenses/>. */

// Emulator.cpp

#include "stdafx.h"
#include <stdio.h>
#include <share.h>
#include "Main.h"
#include "Emulator.h"

#include "Views.h"
#include "emubase/Emubase.h"
#include "SoundGen.h"
#include "util/lz4.h"


//////////////////////////////////////////////////////////////////////


CMotherboard* g_pBoard = nullptr;
NeonConfiguration g_nEmulatorConfiguration;  // Current configuration
bool g_okEmulatorRunning = false;

int m_wEmulatorCPUBpsCount = 0;
uint32_t m_EmulatorCPUBps[MAX_BREAKPOINTCOUNT + 1];
uint32_t m_wEmulatorTempCPUBreakpoint = 0177777;
int m_wEmulatorWatchesCount = 0;
uint16_t m_EmulatorWatches[MAX_BREAKPOINTCOUNT];

bool m_okEmulatorSound = false;
bool m_okEmulatorCovox = false;
uint16_t m_wEmulatorSoundSpeed = 100;

bool m_okEmulatorSerial = false;
FILE* m_fpEmulatorSerialOut = nullptr;

long m_nFrameCount = 0;
uint32_t m_dwTickCount = 0;
int m_nEmulatorSoundChanges = 0;
uint32_t m_dwEmulatorUptime = 0;  // Machine uptime, seconds, from turn on or reset, increments every FRAMERATE frames
long m_nUptimeFrameCount = 0;

uint8_t* g_pEmulatorRam = nullptr;  // RAM values - for change tracking
uint8_t* g_pEmulatorChangedRam = nullptr;  // RAM change flags
uint16_t g_wEmulatorCpuPC = 0;      // Current PC value
uint16_t g_wEmulatorPrevCpuPC = 0;  // Previous PC value

void CALLBACK Emulator_SoundGenCallback(unsigned short L, unsigned short R);


//////////////////////////////////////////////////////////////////////


const LPCTSTR NEON_ROM_FILENAME = _T("pk11.rom");
const size_t NEON_ROM_SIZE = 16384;

bool Emulator_LoadNeonRom()
{
    void * pData = ::calloc(NEON_ROM_SIZE, 1);
    if (pData == nullptr)
        return false;

    FILE* fpFile = ::_tfsopen(NEON_ROM_FILENAME, _T("rb"), _SH_DENYWR);
    if (fpFile != nullptr)
    {
        size_t dwBytesRead = ::fread(pData, 1, NEON_ROM_SIZE, fpFile);
        ::fclose(fpFile);
        if (dwBytesRead != NEON_ROM_SIZE)
        {
            ::free(pData);
            return false;
        }
    }
    else
    {
        HRSRC hRes = NULL;
        DWORD dwDataSize = 0;
        HGLOBAL hResLoaded = NULL;
        void * pResData = nullptr;
        if ((hRes = ::FindResource(NULL, MAKEINTRESOURCE(IDR_NEON_ROM), _T("BIN"))) == NULL ||
            (dwDataSize = ::SizeofResource(NULL, hRes)) < NEON_ROM_SIZE ||
            (hResLoaded = ::LoadResource(NULL, hRes)) == NULL ||
            (pResData = ::LockResource(hResLoaded)) == NULL)
        {
            ::free(pData);
            return false;
        }
        ::memcpy(pData, pResData, NEON_ROM_SIZE);
    }

    g_pBoard->LoadROM((const uint8_t *)pData);
    ::free(pData);
    return true;
}

void CALLBACK Emulator_Instruction_Callback(const CProcessor* pProc, uint16_t address, uint16_t opcode);
void CALLBACK Emulator_Interrupt_Callback(const CProcessor* pProc, uint16_t oldPc, uint16_t vector, bool okHalt);

bool Emulator_Init()
{
    ASSERT(g_pBoard == nullptr);

    CProcessor::Init();

    m_wEmulatorCPUBpsCount = 0;
    for (int i = 0; i <= MAX_BREAKPOINTCOUNT; i++)
    {
        m_EmulatorCPUBps[i] = NOBREAKPOINT;
    }
    m_wEmulatorWatchesCount = 0;
    for (int i = 0; i < MAX_WATCHESCOUNT; i++)
    {
        m_EmulatorWatches[i] = 0177777;
    }

    // Allocate memory for old RAM values
    g_pEmulatorRam = static_cast<uint8_t*>(::calloc(4096 * 1024, 1));
    g_pEmulatorChangedRam = static_cast<uint8_t*>(::calloc(4096 * 1024, 1));

    g_pBoard = new CMotherboard();

    g_pBoard->SetInstructionCallback(Emulator_Instruction_Callback);
    g_pBoard->SetInterruptCallback(Emulator_Interrupt_Callback);

    g_pBoard->Reset();
    Emulator_ClearHistory();

    if (m_okEmulatorSound)
    {
        SoundGen_Initialize(Settings_GetSoundVolume());
        g_pBoard->SetSoundGenCallback(Emulator_SoundGenCallback);
    }

    Emulator_SetSerial(true);  //DEBUG

    return true;
}

void Emulator_Done()
{
    ASSERT(g_pBoard != nullptr);

    CProcessor::Done();

    g_pBoard->SetInstructionCallback(nullptr);
    g_pBoard->SetInterruptCallback(nullptr);
    g_pBoard->SetSoundGenCallback(nullptr);
    SoundGen_Finalize();

    delete g_pBoard;
    g_pBoard = nullptr;

    // Free memory used for old RAM values
    ::free(g_pEmulatorRam);
    ::free(g_pEmulatorChangedRam);
}

bool Emulator_InitConfiguration(NeonConfiguration configuration)
{
    g_pBoard->SetConfiguration((uint16_t)configuration);

    if (!Emulator_LoadNeonRom())
    {
        AlertWarning(_T("Failed to load ROM file."));
        return false;
    }

    g_nEmulatorConfiguration = configuration;

    g_pBoard->Reset();
    Emulator_ClearHistory();

    m_nUptimeFrameCount = 0;
    m_dwEmulatorUptime = 0;

    return true;
}

void Emulator_Start()
{
    g_okEmulatorRunning = true;

    // Set title bar text
    MainWindow_UpdateWindowTitle();
    MainWindow_UpdateMenu();

    m_nFrameCount = 0;
    m_dwTickCount = GetTickCount();

    // For proper breakpoint processing
    if (m_wEmulatorCPUBpsCount != 0)
    {
        g_pBoard->GetCPU()->ClearInternalTick();
    }
}
void Emulator_Stop()
{
    g_okEmulatorRunning = false;

    Emulator_SetTempCPUBreakpoint(0177777, false);

    if (m_fpEmulatorSerialOut != nullptr)
        ::fflush(m_fpEmulatorSerialOut);

    // Reset title bar message
    MainWindow_UpdateWindowTitle();
    MainWindow_UpdateMenu();

    // Reset FPS and Sound indicators
    MainWindow_SetStatusbarText(StatusbarPartFPS, nullptr);
    MainWindow_SetStatusbarText(StatusbarPartSound, nullptr);
    m_nEmulatorSoundChanges = 0;

    MainWindow_UpdateAllViews();
}

void Emulator_Reset()
{
    ASSERT(g_pBoard != nullptr);

    g_pBoard->Reset();
    Emulator_ClearHistory();

    m_nUptimeFrameCount = 0;
    m_dwEmulatorUptime = 0;

    MainWindow_UpdateAllViews();
}

void Emulator_SetTimer64or50(bool value)
{
    g_pBoard->SetTimer50or64(value);
}

bool Emulator_AddCPUBreakpoint(uint16_t address, bool ishalt)
{
    if (m_wEmulatorCPUBpsCount == MAX_BREAKPOINTCOUNT - 1)
        return false;
    uint32_t bpvalue = ((uint32_t)address) | (ishalt ? BREAKPOINT_HALT : 0);
    for (int i = 0; i < m_wEmulatorCPUBpsCount; i++)  // Check if the BP exists
    {
        if (m_EmulatorCPUBps[i] == bpvalue)
            return false;  // Already in the list
    }
    for (int i = 0; i < MAX_BREAKPOINTCOUNT; i++)  // Put in the first empty cell
    {
        if (m_EmulatorCPUBps[i] > bpvalue)  // found the place
        {
            memcpy(m_EmulatorCPUBps + i + 1, m_EmulatorCPUBps + i, sizeof(uint32_t) * (m_wEmulatorCPUBpsCount - i));
            m_EmulatorCPUBps[i] = bpvalue;
            break;
        }
        if (m_EmulatorCPUBps[i] == NOBREAKPOINT)  // found empty place
        {
            m_EmulatorCPUBps[i] = bpvalue;
            break;
        }
    }
    m_wEmulatorCPUBpsCount++;
    return true;
}
bool Emulator_RemoveCPUBreakpoint(uint16_t address, bool ishalt)
{
    uint32_t bpvalue = ((uint32_t)address) | (ishalt ? BREAKPOINT_HALT : 0);
    return Emulator_RemoveCPUBreakpoint(bpvalue);
}
bool Emulator_RemoveCPUBreakpoint(uint32_t bpvalue)
{
    if (m_wEmulatorCPUBpsCount == 0)
        return false;
    for (int i = 0; i < MAX_BREAKPOINTCOUNT; i++)
    {
        if (m_EmulatorCPUBps[i] == bpvalue)
        {
            m_EmulatorCPUBps[i] = NOBREAKPOINT;
            m_wEmulatorCPUBpsCount--;
            if (m_wEmulatorCPUBpsCount > i)  // fill the hole
            {
                memcpy(m_EmulatorCPUBps + i, m_EmulatorCPUBps + i + 1, sizeof(uint32_t) * (m_wEmulatorCPUBpsCount - i));
                m_EmulatorCPUBps[m_wEmulatorCPUBpsCount] = NOBREAKPOINT;
            }
            return true;
        }
    }
    return false;
}
void Emulator_SetTempCPUBreakpoint(uint16_t address, bool ishalt)
{
    if (m_wEmulatorTempCPUBreakpoint != NOBREAKPOINT)
        Emulator_RemoveCPUBreakpoint(m_wEmulatorTempCPUBreakpoint);
    if (address == 0177777)
    {
        m_wEmulatorTempCPUBreakpoint = NOBREAKPOINT;
        return;
    }
    uint32_t bpvalue = ((uint32_t)address) | (ishalt ? BREAKPOINT_HALT : 0);
    for (int i = 0; i < MAX_BREAKPOINTCOUNT; i++)
    {
        if (m_EmulatorCPUBps[i] == bpvalue)
            return;  // We have regular breakpoint with the same address
    }
    m_wEmulatorTempCPUBreakpoint = bpvalue;
    m_EmulatorCPUBps[m_wEmulatorCPUBpsCount] = bpvalue;
    m_wEmulatorCPUBpsCount++;
}
const uint32_t* Emulator_GetCPUBreakpointList() { return m_EmulatorCPUBps; }
bool Emulator_IsBreakpoint()
{
    uint16_t address = g_pBoard->GetCPU()->GetPC();
    uint32_t bpvalue = ((uint32_t)address) | (g_pBoard->GetCPU()->IsHaltMode() ? BREAKPOINT_HALT : 0);
    if (m_wEmulatorCPUBpsCount > 0)
    {
        for (int i = 0; i < m_wEmulatorCPUBpsCount; i++)
        {
            if (bpvalue == m_EmulatorCPUBps[i])
                return true;
        }
    }
    return false;
}
bool Emulator_IsBreakpoint(uint16_t address, bool ishalt)
{
    if (m_wEmulatorCPUBpsCount == 0)
        return false;
    uint32_t bpvalue = ((uint32_t)address) | (ishalt ? BREAKPOINT_HALT : 0);
    for (int i = 0; i < m_wEmulatorCPUBpsCount; i++)
    {
        if (bpvalue == m_EmulatorCPUBps[i])
            return true;
    }
    return false;
}
void Emulator_RemoveAllBreakpoints()
{
    for (int i = 0; i < MAX_BREAKPOINTCOUNT; i++)
        m_EmulatorCPUBps[i] = NOBREAKPOINT;
    m_wEmulatorCPUBpsCount = 0;
}

const uint16_t* Emulator_GetWatchList() { return m_EmulatorWatches; }
bool Emulator_AddWatch(uint16_t address)
{
    if (m_wEmulatorWatchesCount == MAX_WATCHESCOUNT - 1 || address == 0177777)
        return false;
    for (int i = 0; i < m_wEmulatorWatchesCount; i++)  // Check if the BP exists
    {
        if (m_EmulatorWatches[i] == address)
            return false;  // Already in the list
    }
    for (int i = 0; i < MAX_BREAKPOINTCOUNT; i++)  // Put in the first empty cell
    {
        if (m_EmulatorWatches[i] == 0177777)
        {
            m_EmulatorWatches[i] = address;
            break;
        }
    }
    m_wEmulatorWatchesCount++;
    return true;
}
bool Emulator_RemoveWatch(uint16_t address)
{
    if (m_wEmulatorWatchesCount == 0 || address == 0177777)
        return false;
    for (int i = 0; i < MAX_WATCHESCOUNT; i++)
    {
        if (m_EmulatorWatches[i] == address)
        {
            m_EmulatorWatches[i] = 0177777;
            m_wEmulatorWatchesCount--;
            if (m_wEmulatorWatchesCount > i)  // fill the hole
            {
                m_EmulatorWatches[i] = m_EmulatorWatches[m_wEmulatorWatchesCount];
                m_EmulatorWatches[m_wEmulatorWatchesCount] = 0177777;
            }
            return true;
        }
    }
    return false;
}
void Emulator_RemoveAllWatches()
{
    for (int i = 0; i < MAX_WATCHESCOUNT; i++)
        m_EmulatorWatches[i] = 0177777;
    m_wEmulatorWatchesCount = 0;
}

void Emulator_SetSpeed(uint16_t realspeed)
{
    uint16_t speedpercent;
    switch (realspeed)
    {
    case 0: speedpercent = 500; break;
    case 1: speedpercent = 100; break;
    case 2: speedpercent = 200; break;
    case 3: speedpercent = 400; break;
    case 0x7fff: speedpercent = 50; break;
    case 0x7ffe: speedpercent = 25; break;
    case 0x7ffd: speedpercent = 10; break;
    default: speedpercent = 100; break;
    }
    m_wEmulatorSoundSpeed = speedpercent;

    if (m_okEmulatorSound)
        SoundGen_SetSpeed(m_wEmulatorSoundSpeed);
}

void Emulator_SetSound(bool soundOnOff)
{
    if (m_okEmulatorSound != soundOnOff)
    {
        if (soundOnOff)
        {
            SoundGen_Initialize(Settings_GetSoundVolume());
            SoundGen_SetSpeed(m_wEmulatorSoundSpeed);
            g_pBoard->SetSoundGenCallback(Emulator_SoundGenCallback);
        }
        else
        {
            g_pBoard->SetSoundGenCallback(nullptr);
            SoundGen_Finalize();
        }
    }

    m_okEmulatorSound = soundOnOff;
}

void Emulator_SetCovox(bool covoxOnOff)
{
    m_okEmulatorCovox = covoxOnOff;
}

void CALLBACK Emulator_SerialOut_Callback(uint8_t byte)
{
    if (m_fpEmulatorSerialOut != nullptr)
    {
        ::fwrite(&byte, 1, 1, m_fpEmulatorSerialOut);
    }
}

void Emulator_SetSerial(bool onOff)
{
    if (m_okEmulatorSerial == onOff)
        return;

    if (!onOff)
    {
        g_pBoard->SetSerialOutCallback(nullptr);
        if (m_fpEmulatorSerialOut != nullptr)
        {
            ::fflush(m_fpEmulatorSerialOut);
            ::fclose(m_fpEmulatorSerialOut);
        }
    }
    else
    {
        g_pBoard->SetSerialOutCallback(Emulator_SerialOut_Callback);
        m_fpEmulatorSerialOut = ::_tfopen(_T("serial.log"), _T("wb"));
    }

    m_okEmulatorSerial = onOff;
}

void Emulator_UpdateKeyboardMatrix(const uint8_t matrix[8])
{
    g_pBoard->UpdateKeyboardMatrix(matrix);
}


// Instruction history: ring buffer filled by Emulator_Instruction_Callback
static InstructionRecord m_InstrHistory[INSTR_HISTORY_SIZE];
static int m_InstrHistoryHead = 0;    // Index of the next record to write
static int m_InstrHistoryLength = 0;  // Number of valid records

int Emulator_GetHistoryLength()
{
    return m_InstrHistoryLength;
}

// Index 0 is the most recent instruction
const InstructionRecord& Emulator_GetHistoryRecord(int index)
{
    ASSERT(index >= 0 && index < m_InstrHistoryLength);
    return m_InstrHistory[(m_InstrHistoryHead - 1 - index) & (INSTR_HISTORY_SIZE - 1)];
}

void Emulator_ClearHistory()
{
    m_InstrHistoryHead = 0;
    m_InstrHistoryLength = 0;
}

// Take the next slot of the history ring; the caller fills the record
static InstructionRecord& Emulator_AddHistoryRecord()
{
    InstructionRecord& record = m_InstrHistory[m_InstrHistoryHead];
    m_InstrHistoryHead = (m_InstrHistoryHead + 1) & (INSTR_HISTORY_SIZE - 1);
    if (m_InstrHistoryLength < INSTR_HISTORY_SIZE)
        m_InstrHistoryLength++;
    return record;
}

// Short name of the interrupt vector
LPCTSTR Emulator_GetInterruptName(uint16_t vector)
{
    switch (vector)
    {
    case 0000: return _T("START");
    case 0004: return _T("BUS/ILLG");
    case 0010: return _T("RSVD/FIS");
    case 0014: return _T("BPT/TBIT");
    case 0020: return _T("IOT");
    case 0024: return _T("ACLO");
    case 0030: return _T("EMT");
    case 0034: return _T("TRAP");
    case 0100: return _T("EVNT");
    case 0170: return _T("HALT");
    case 0174: return _T("BUSERR");
    case 0274: return _T("VIRQ");
    default:   return _T("???");
    }
}

// Called by the CPU before each instruction is executed; installed always, records history and writes trace
void CALLBACK Emulator_Instruction_Callback(const CProcessor* pProc, uint16_t address, uint16_t opcode)
{
    address &= ~1;
    bool okHaltMode = pProc->IsHaltMode();

    InstructionRecord& record = Emulator_AddHistoryRecord();
    record.pc = address;
    record.psw = pProc->GetPSW();
    record.halt = okHaltMode;
    record.interrupt = false;
    record.words[0] = opcode;
    int addrtype;
    for (int i = 1; i < 4; i++)
        record.words[i] = g_pBoard->GetWordView((uint16_t)(address + i * 2), okHaltMode, true, &addrtype);

#if !defined(PRODUCT)
    if ((g_pBoard->GetTrace() & TRACE_CPU) == 0)
        return;

    TCHAR bufaddr[8];
    PrintOctalValue(bufaddr, address);
    bufaddr[6] = okHaltMode ? 'H' : 'U';
    bufaddr[7] = 0;

    TCHAR instr[8];
    TCHAR args[32];
    DisassembleInstruction(record.words, address, instr, args);

    DebugLogFormat(_T("%s\t%s\t%s\r\n"), bufaddr, instr, args);
#endif // !PRODUCT
}

// Called by the CPU when an interrupt has been taken, the new PC/PSW are already loaded;
// installed always, records history and writes trace
void CALLBACK Emulator_Interrupt_Callback(const CProcessor* pProc, uint16_t oldPc, uint16_t vector, bool okHalt)
{
    InstructionRecord& record = Emulator_AddHistoryRecord();
    record.pc = oldPc;
    record.words[0] = vector;
    record.words[1] = pProc->GetPC();
    record.words[2] = pProc->GetPSW();
    record.words[3] = 0;
    record.psw = pProc->GetPSW();
    record.halt = okHalt;
    record.interrupt = true;

#if !defined(PRODUCT)
    if ((g_pBoard->GetTrace() & TRACE_CPUINT) == 0)
        return;

    TCHAR bufaddr[8], bufvector[7], bufnewpc[7];
    PrintOctalValue(bufaddr, oldPc);
    bufaddr[6] = okHalt ? 'H' : 'U';
    bufaddr[7] = 0;
    PrintOctalValue(bufvector, vector);
    PrintOctalValue(bufnewpc, pProc->GetPC());

    DebugLogFormat(_T("%s\tINT\t%s\t%s\t%s\r\n"),
            bufaddr, bufvector, Emulator_GetInterruptName(vector), bufnewpc);
#endif // !PRODUCT
}

#if !defined(PRODUCT)

void Emulator_SetTrace(uint32_t dwTrace)
{
    g_pBoard->SetTrace(dwTrace);
}

#endif // !PRODUCT

bool Emulator_SystemFrame()
{
    g_pBoard->SetCPUBreakpoints(m_wEmulatorCPUBpsCount > 0 ? m_EmulatorCPUBps : nullptr);

    ScreenView_ScanKeyboard();
    if (Settings_GetMouse())
        ScreenView_UpdateMouse();

    if (!g_pBoard->SystemFrame())
    {
        CProcessor* pProc = g_pBoard->GetCPU();
        uint16_t address = pProc->GetPC();
        bool okHaltMode = pProc->IsHaltMode();
        uint32_t bpvalue = ((uint32_t)address) | (okHaltMode ? BREAKPOINT_HALT : 0);
        TCHAR huch = (bpvalue & BREAKPOINT_HALT) != 0 ? _T('H') : _T('U');
        if (address != m_wEmulatorTempCPUBreakpoint)
            DebugPrintFormat(_T("Breakpoint hit at %c%06ho\r\n"), huch, address);
        return false;
    }

    // Calculate frames per second
    m_nFrameCount++;
    uint32_t dwCurrentTicks = GetTickCount();
    uint32_t nTicksElapsed = dwCurrentTicks - m_dwTickCount;
    if (nTicksElapsed >= 1200)
    {
        double dFramesPerSecond = m_nFrameCount * 1000.0 / nTicksElapsed;
        double dSpeed = dFramesPerSecond / FRAMERATE * 100;
        TCHAR buffer[16];
        _sntprintf(buffer, sizeof(buffer) / sizeof(TCHAR) - 1, _T("%03.f%%"), dSpeed);
        MainWindow_SetStatusbarText(StatusbarPartFPS, buffer);

        bool floppyEngine = g_pBoard->IsFloppyEngineOn();
        MainWindow_SetStatusbarText(StatusbarPartFloppyEngine, floppyEngine ? _T("FD Motor") : nullptr);

        m_nFrameCount = 0;
        m_dwTickCount = dwCurrentTicks;
    }

    // Calculate emulator uptime (FRAMERATE frames per second)
    m_nUptimeFrameCount++;
    if (m_nUptimeFrameCount >= FRAMERATE)
    {
        m_dwEmulatorUptime++;
        m_nUptimeFrameCount = 0;

        int seconds = (int) (m_dwEmulatorUptime % 60);
        int minutes = (int) (m_dwEmulatorUptime / 60 % 60);
        int hours   = (int) (m_dwEmulatorUptime / 3600 % 60);

        TCHAR buffer[20];
        swprintf_s(buffer, 20, _T("Uptime: %02d:%02d:%02d"), hours, minutes, seconds);
        MainWindow_SetStatusbarText(StatusbarPartUptime, buffer);
    }

    // Update "Sound" indicator every 1/5 second
    m_nEmulatorSoundChanges += g_pBoard->GetSoundChanges();
    if (m_nUptimeFrameCount % (FRAMERATE / 5) == 0)
    {
        bool soundOn = m_nEmulatorSoundChanges > 0;
        MainWindow_SetStatusbarText(StatusbarPartSound, soundOn ? _T("Sound") : nullptr);
        m_nEmulatorSoundChanges = 0;
    }

    return true;
}

void CALLBACK Emulator_SoundGenCallback(unsigned short L, unsigned short R)
{
    if (m_okEmulatorCovox)
    {
        // Get lower byte from printer port output register
        unsigned short data = g_pBoard->GetPrinterOutPort();
        // Merge with channel data: both are signed, covox byte is centered; halve the sum to avoid overflow
        int covox = (int)((data & 0xff) << 7) - 0x4000;
        L = (unsigned short)(short)(((int)(short)L + covox) / 2);
        R = (unsigned short)(short)(((int)(short)R + covox) / 2);
    }

    SoundGen_FeedDAC(L, R);
}

// Update cached values after Run or Step
void Emulator_OnUpdate()
{
    // Update stored PC value
    g_wEmulatorPrevCpuPC = g_wEmulatorCpuPC;
    g_wEmulatorCpuPC = g_pBoard->GetCPU()->GetPC();

    // Update memory change flags
    uint32_t ramSize = g_pBoard->GetRamSizeBytes();
    uint8_t* pOld = g_pEmulatorRam;
    uint8_t* pChanged = g_pEmulatorChangedRam;
    uint32_t addr = 0;
    do
    {
        uint8_t newvalue = g_pBoard->GetRAMByte(addr);
        uint8_t oldvalue = *pOld;
        *pChanged = newvalue ^ oldvalue;
        *pOld = newvalue;
        addr++;
        pOld++;  pChanged++;
    }
    while (addr < ramSize);
}

// Get RAM change flag
uint16_t Emulator_GetChangeRamStatus(uint32_t address)
{
    if (address >= g_pBoard->GetRamSizeBytes() - 1)
        return 0;
    return *((uint16_t*)(g_pEmulatorChangedRam + address));
}

// Прототип функции, вызываемой для каждой сформированной строки экрана
typedef void (CALLBACK* SCREEN_LINE_CALLBACK)(uint32_t* pImageBits, const uint32_t* pLineBits, int line);

void CALLBACK PrepareScreenLine416x300(uint32_t* pImageBits, const uint32_t* pLineBits, int line);
void CALLBACK PrepareScreenLine624x450(uint32_t* pImageBits, const uint32_t* pLineBits, int line);
void CALLBACK PrepareScreenLine832x600(uint32_t* pImageBits, const uint32_t* pLineBits, int line);
void CALLBACK PrepareScreenLine1040x750(uint32_t* pImageBits, const uint32_t* pLineBits, int line);
void CALLBACK PrepareScreenLine1248x900(uint32_t* pImageBits, const uint32_t* pLineBits, int line);
void CALLBACK PrepareScreenLine1456x1050(uint32_t* pImageBits, const uint32_t* pLineBits, int line);
void CALLBACK PrepareScreenLine1664x1200(uint32_t* pImageBits, const uint32_t* pLineBits, int line);

struct ScreenModeStruct
{
    int width;
    int height;
    SCREEN_LINE_CALLBACK lineCallback;
}
static ScreenModeReference[] =
{
    // wid  hei  callback                           size      scaleX scaleY   notes
    {  416,  300, PrepareScreenLine416x300  },  //  416 x 300   0.5     1      Debug mode
    {  624,  450, PrepareScreenLine624x450  },  //  624 x 450   0.75    1.5
    {  832,  600, PrepareScreenLine832x600  },  //  832 x 600   1       2
    { 1040,  750, PrepareScreenLine1040x750 },  // 1040 x 750   1.25    2.5
    { 1248,  900, PrepareScreenLine1248x900 },  // 1248 x 900   1.5     3
    { 1456, 1050, PrepareScreenLine1456x1050 }, // 1456 x 1050  1.75    3.5
    { 1664, 1200, PrepareScreenLine1664x1200 }, // 1664 x 1200  2       4
};

void Emulator_GetScreenSize(int scrmode, int* pwid, int* phei)
{
    if (scrmode < 0 || scrmode >= sizeof(ScreenModeReference) / sizeof(ScreenModeStruct))
        return;
    ScreenModeStruct* pinfo = ScreenModeReference + scrmode;
    *pwid = pinfo->width;
    *phei = pinfo->height;
}

void Emulator_PrepareScreenLines(void* pImageBits, SCREEN_LINE_CALLBACK lineCallback);

void Emulator_PrepareScreenRGB32(void* pImageBits, int screenMode)
{
    if (pImageBits == nullptr) return;

    // Render to bitmap
    SCREEN_LINE_CALLBACK lineCallback = ScreenModeReference[screenMode].lineCallback;
    Emulator_PrepareScreenLines(pImageBits, lineCallback);
}

uint32_t Color16Convert(uint16_t color)
{
    return RGB(
            (color & 0x0300) >> 2 | (color & 0x0007) << 3 | (color & 0x0300) >> 7,
            (color & 0xe000) >> 8 | (color & 0x00e0) >> 3 | (color & 0xC000) >> 14,
            (color & 0x1C00) >> 5 | (color & 0x0018) | (color & 0x1C00) >> 10);
}

#define FILL1PIXEL(color) { *plinebits++ = color; }
#define FILL2PIXELS(color) { *plinebits++ = color; *plinebits++ = color; }
#define FILL4PIXELS(color) { *plinebits++ = color; *plinebits++ = color; *plinebits++ = color; *plinebits++ = color; }
#define FILL8PIXELS(color) { \
    *plinebits++ = color; *plinebits++ = color; *plinebits++ = color; *plinebits++ = color; \
    *plinebits++ = color; *plinebits++ = color; *plinebits++ = color; *plinebits++ = color; \
}
// Выражение для получения 16-разрядного цвета из палитры; pala = адрес старшего байта
#define GETPALETTEHILO(pala) ((uint16_t)(pBoard->GetRAMByteView(pala) << 8) | pBoard->GetRAMByteView((pala) + 256))

// Адрес палитры для видеоотрезка; otrhi = старшее слово дескриптора отрезка
static uint32_t GetSegmentPaletteAddr(uint16_t otrhi, uint32_t tapaddr)
{
    uint16_t otrvn = (otrhi >> 6) & 3;  // VN1 VN0 - бит/точку
    bool otrpb = (otrhi & 0x8000) != 0;
    uint32_t paladdr = tapaddr;
    if (otrvn == 3 && otrpb)  // Многоцветный режим
    {
        paladdr += (otrhi & 0x10) ? 1024 + 512 : 1024;
    }
    else
    {
        paladdr += (otrpb ? 512 : 0) + (otrvn * 64);
        uint32_t otrpn = (otrhi >> 4) & 3;  // PN1 PN0 - номер палитры
        paladdr += otrpn * 16;
    }
    return paladdr;
}

// Цвет бордюра видеоотрезка по адресу его палитры
static uint32_t GetSegmentBorderColor(const CMotherboard* pBoard, uint32_t paladdr)
{
    uint16_t palbhi = pBoard->GetRAMWordView(paladdr);
    uint16_t palblo = pBoard->GetRAMWordView(paladdr + 256);
    return Color16Convert((uint16_t)((palbhi & 0xff) << 8 | (palblo & 0xff)));
}

// Формирует 300 строк экрана; для каждой сформированной строки вызывает функцию lineCallback
void Emulator_PrepareScreenLines(void* pImageBits, SCREEN_LINE_CALLBACK lineCallback)
{
    if (pImageBits == nullptr || lineCallback == nullptr || g_pBoard == nullptr) return;

    uint32_t linebits[NEON_SCREEN_WIDTH];  // буфер под строку

    const CMotherboard* pBoard = g_pBoard;

    uint16_t vdptaslo = pBoard->GetRAMWordView(0000010);  // VDPTAS
    uint16_t vdptashi = pBoard->GetRAMWordView(0000012);  // VDPTAS
    uint16_t vdptaplo = pBoard->GetRAMWordView(0000004);  // VDPTAP
    uint16_t vdptaphi = pBoard->GetRAMWordView(0000006);  // VDPTAP

    uint32_t tasaddr = (((uint32_t)vdptaslo) << 2) | (((uint32_t)(vdptashi & 0x000f)) << 18);
    uint32_t tapaddr = (((uint32_t)vdptaplo) << 2) | (((uint32_t)(vdptaphi & 0x000f)) << 18);
    uint16_t pal0 = GETPALETTEHILO(tapaddr);
    uint32_t colorBorder = Color16Convert(pal0);  // Глобальный цвет бордюра

    for (int line = -2; line < 300; line++)  // Цикл по строкам -2..299, первые две строки не видны
    {
        uint16_t linelo = pBoard->GetRAMWordView(tasaddr);
        uint16_t linehi = pBoard->GetRAMWordView(tasaddr + 2);
        tasaddr += 4;
        if (line < 0)
            continue;

        uint32_t* plinebits = linebits;
        uint32_t lineaddr = (((uint32_t)linelo) << 2) | (((uint32_t)(linehi & 0x000f)) << 18);
        int bar = 52;  // Счётчик полосок от 52 к 0
        for (;;)  // Цикл по видеоотрезкам строки, до полного заполнения строки
        {
            uint16_t otrlo = pBoard->GetRAMWordView(lineaddr);
            uint16_t otrhi = pBoard->GetRAMWordView(lineaddr + 2);
            lineaddr += 4;
            // Получаем параметры отрезка
            int otrcount = 32 - (otrhi >> 10) & 037;  // Длина отрезка в 32-разрядных словах
            if (otrcount == 0) otrcount = 32;
            uint32_t otraddr = (((uint32_t)otrlo) << 2) | (((uint32_t)otrhi & 0x000f) << 18);
            bool otrpb = (otrhi & 0x8000) != 0;
            uint16_t vmode = (otrhi >> 6) & 0x0f;  // биты VD1 VD0 VN1 VN0
            // Получить адрес палитры и цвет бордюра отрезка
            uint32_t paladdr = GetSegmentPaletteAddr(otrhi, tapaddr);
            uint32_t colorb = GetSegmentBorderColor(pBoard, paladdr);
            // Определяем, сколько 16-пиксельных полосок нужно заполнить;
            // если отрезок не последний в строке, то его последняя полоска - бордюр
            int barcount = otrcount * 2;
            bool hasBorder = barcount < bar;
            if (hasBorder)
                barcount--;
            else
                barcount = bar;
            bar -= barcount;
            // Заполняем отрезок
            if (vmode == 0)  // VM1, плотность видео-строки 52 байта, со сдвигом влево на 2 байта
            {
                uint16_t pal14hi = pBoard->GetRAMWordView(paladdr + 14);
                uint16_t pal14lo = pBoard->GetRAMWordView(paladdr + 14 + 256);
                uint32_t color0 = Color16Convert((uint16_t)((pal14hi & 0xff) << 8 | (pal14lo & 0xff)));
                uint32_t color1 = Color16Convert((uint16_t)((pal14hi & 0xff00) | (pal14lo & 0xff00) >> 8));
                while (barcount > 0)
                {
                    uint16_t bits = pBoard->GetRAMByteView(otraddr);
                    otraddr++;
                    uint32_t color = (bits & 1) ? color1 : color0;
                    FILL2PIXELS(color)
                    color = (bits & 2) ? color1 : color0;
                    FILL2PIXELS(color)
                    color = (bits & 4) ? color1 : color0;
                    FILL2PIXELS(color)
                    color = (bits & 8) ? color1 : color0;
                    FILL2PIXELS(color)
                    color = (bits & 16) ? color1 : color0;
                    FILL2PIXELS(color)
                    color = (bits & 32) ? color1 : color0;
                    FILL2PIXELS(color)
                    color = (bits & 64) ? color1 : color0;
                    FILL2PIXELS(color)
                    color = (bits & 128) ? color1 : color0;
                    FILL2PIXELS(color)
                    barcount--;
                }
            }
            else if (vmode == 1)  // VM2, плотность видео-строки 52 байта
            {
                while (barcount > 0)
                {
                    uint8_t bits = pBoard->GetRAMByteView(otraddr);  // читаем байт - выводим 16 пикселей
                    otraddr++;
                    uint32_t palc = paladdr + 12 + (bits & 3);
                    uint16_t c = GETPALETTEHILO(palc);
                    uint32_t color = Color16Convert(c);
                    FILL4PIXELS(color)
                    palc = paladdr + 12 + ((bits >> 2) & 3);
                    c = GETPALETTEHILO(palc);
                    color = Color16Convert(c);
                    FILL4PIXELS(color)
                    palc = paladdr + 12 + ((bits >> 4) & 3);
                    c = GETPALETTEHILO(palc);
                    color = Color16Convert(c);
                    FILL4PIXELS(color)
                    palc = paladdr + 12 + (bits >> 6);
                    c = GETPALETTEHILO(palc);
                    color = Color16Convert(c);
                    FILL4PIXELS(color)
                    barcount--;
                }
            }
            else if (vmode == 2 || vmode == 6 ||
                    (vmode == 3 && !otrpb) ||
                    (vmode == 7 && !otrpb))  // VM4, плотность видео-строки 52 байта
            {
                while (barcount > 0)
                {
                    uint8_t bits = pBoard->GetRAMByteView(otraddr);  // читаем байт - выводим 16 пикселей
                    otraddr++;
                    uint32_t palc = paladdr + (bits & 15);
                    uint16_t c = GETPALETTEHILO(palc);
                    uint32_t color = Color16Convert(c);
                    FILL8PIXELS(color)
                    palc = paladdr + (bits >> 4);
                    c = GETPALETTEHILO(palc);
                    color = Color16Convert(c);
                    FILL8PIXELS(color)
                    barcount--;
                }
            }
            else if ((vmode == 3 && otrpb) ||
                    (vmode == 7 && otrpb))  // VM8, плотность видео-строки 52 байта
            {
                while (barcount > 0)
                {
                    uint8_t bits = pBoard->GetRAMByteView(otraddr);  // читаем байт - выводим 16 пикселей
                    otraddr++;
                    uint32_t palc = paladdr + bits;
                    uint16_t c = GETPALETTEHILO(palc);
                    uint32_t color = Color16Convert(c);
                    FILL8PIXELS(color)
                    FILL8PIXELS(color)
                    barcount--;
                }
            }
            else if (vmode == 4)  // VM1, плотность видео-строки 52 байта
            {
                uint16_t pal14hi = pBoard->GetRAMWordView(paladdr + 14);
                uint16_t pal14lo = pBoard->GetRAMWordView(paladdr + 14 + 256);
                uint32_t color0 = Color16Convert((uint16_t)((pal14hi & 0xff) << 8 | (pal14lo & 0xff)));
                uint32_t color1 = Color16Convert((uint16_t)((pal14hi & 0xff00) | (pal14lo & 0xff00) >> 8));
                while (barcount > 0)
                {
                    uint16_t bits = pBoard->GetRAMWordView(otraddr & ~1);
                    if (otraddr & 1) bits = bits >> 8;
                    otraddr++;
                    uint32_t color = (bits & 1) ? color1 : color0;
                    FILL2PIXELS(color)
                    color = (bits & 2) ? color1 : color0;
                    FILL2PIXELS(color)
                    color = (bits & 4) ? color1 : color0;
                    FILL2PIXELS(color)
                    color = (bits & 8) ? color1 : color0;
                    FILL2PIXELS(color)
                    color = (bits & 16) ? color1 : color0;
                    FILL2PIXELS(color)
                    color = (bits & 32) ? color1 : color0;
                    FILL2PIXELS(color)
                    color = (bits & 64) ? color1 : color0;
                    FILL2PIXELS(color)
                    color = (bits & 128) ? color1 : color0;
                    FILL2PIXELS(color)
                    barcount--;
                }
            }
            else if (vmode == 5)  // VM2, плотность видео-строки 52 байта
            {
                while (barcount > 0)
                {
                    uint8_t bits = pBoard->GetRAMByteView(otraddr);  // читаем байт - выводим 16 пикселей
                    otraddr++;
                    uint32_t palc0 = (paladdr + 12 + (bits & 3));
                    uint16_t c0 = GETPALETTEHILO(palc0);
                    uint32_t color0 = Color16Convert(c0);
                    FILL4PIXELS(color0)
                    uint32_t palc1 = (paladdr + 12 + ((bits >> 2) & 3));
                    uint16_t c1 = GETPALETTEHILO(palc1);
                    uint32_t color1 = Color16Convert(c1);
                    FILL4PIXELS(color1)
                    uint32_t palc2 = (paladdr + 12 + ((bits >> 4) & 3));
                    uint16_t c2 = GETPALETTEHILO(palc2);
                    uint32_t color2 = Color16Convert(c2);
                    FILL4PIXELS(color2)
                    uint32_t palc3 = (paladdr + 12 + ((bits >> 6) & 3));
                    uint16_t c3 = GETPALETTEHILO(palc3);
                    uint32_t color3 = Color16Convert(c3);
                    FILL4PIXELS(color3)
                    barcount--;
                }
            }
            else if (vmode == 8)  // VM1, плотность видео-строки 104 байта
            {
                uint16_t pal14hi = pBoard->GetRAMWordView(paladdr + 14);
                uint16_t pal14lo = pBoard->GetRAMWordView(paladdr + 14 + 256);
                uint32_t color0 = Color16Convert((uint16_t)((pal14hi & 0xff) << 8 | (pal14lo & 0xff)));
                uint32_t color1 = Color16Convert((uint16_t)((pal14hi & 0xff00) | (pal14lo & 0xff00) >> 8));
                while (barcount > 0)
                {
                    uint16_t bits = pBoard->GetRAMWordView(otraddr);
                    otraddr += 2;
                    uint32_t color = (bits & 1) ? color1 : color0;
                    FILL1PIXEL(color)
                    color = (bits & 2) ? color1 : color0;
                    FILL1PIXEL(color)
                    color = (bits & 4) ? color1 : color0;
                    FILL1PIXEL(color)
                    color = (bits & 8) ? color1 : color0;
                    FILL1PIXEL(color)
                    color = (bits & 16) ? color1 : color0;
                    FILL1PIXEL(color)
                    color = (bits & 32) ? color1 : color0;
                    FILL1PIXEL(color)
                    color = (bits & 64) ? color1 : color0;
                    FILL1PIXEL(color)
                    color = (bits & 128) ? color1 : color0;
                    FILL1PIXEL(color)
                    color = (bits & 0x0100) ? color1 : color0;
                    FILL1PIXEL(color)
                    color = (bits & 0x0200) ? color1 : color0;
                    FILL1PIXEL(color)
                    color = (bits & 0x0400) ? color1 : color0;
                    FILL1PIXEL(color)
                    color = (bits & 0x0800) ? color1 : color0;
                    FILL1PIXEL(color)
                    color = (bits & 0x1000) ? color1 : color0;
                    FILL1PIXEL(color)
                    color = (bits & 0x2000) ? color1 : color0;
                    FILL1PIXEL(color)
                    color = (bits & 0x4000) ? color1 : color0;
                    FILL1PIXEL(color)
                    color = (bits & 0x8000) ? color1 : color0;
                    FILL1PIXEL(color)
                    barcount--;
                }
            }
            else if (vmode == 9)
            {
                while (barcount > 0)
                {
                    uint16_t bits = pBoard->GetRAMWordView(otraddr);  // читаем слово - выводим 16 пикселей
                    otraddr += 2;
                    uint32_t palc0 = (paladdr + 12 + (bits & 3));
                    uint16_t c0 = GETPALETTEHILO(palc0);
                    uint32_t color0 = Color16Convert(c0);
                    FILL2PIXELS(color0)
                    uint32_t palc1 = (paladdr + 12 + ((bits >> 2) & 3));
                    uint16_t c1 = GETPALETTEHILO(palc1);
                    uint32_t color1 = Color16Convert(c1);
                    FILL2PIXELS(color1)
                    uint32_t palc2 = (paladdr + 12 + ((bits >> 4) & 3));
                    uint16_t c2 = GETPALETTEHILO(palc2);
                    uint32_t color2 = Color16Convert(c2);
                    FILL2PIXELS(color2)
                    uint32_t palc3 = (paladdr + 12 + ((bits >> 6) & 3));
                    uint16_t c3 = GETPALETTEHILO(palc3);
                    uint32_t color3 = Color16Convert(c3);
                    FILL2PIXELS(color3)
                    uint32_t palc4 = (paladdr + 12 + ((bits >> 8) & 3));
                    uint16_t c4 = GETPALETTEHILO(palc4);
                    uint32_t color4 = Color16Convert(c4);
                    FILL2PIXELS(color4)
                    uint32_t palc5 = (paladdr + 12 + ((bits >> 10) & 3));
                    uint16_t c5 = GETPALETTEHILO(palc5);
                    uint32_t color5 = Color16Convert(c5);
                    FILL2PIXELS(color5)
                    uint32_t palc6 = (paladdr + 12 + ((bits >> 12) & 3));
                    uint16_t c6 = GETPALETTEHILO(palc6);
                    uint32_t color6 = Color16Convert(c6);
                    FILL2PIXELS(color6)
                    uint32_t palc7 = (paladdr + 12 + ((bits >> 14) & 3));
                    uint16_t c7 = GETPALETTEHILO(palc7);
                    uint32_t color7 = Color16Convert(c7);
                    FILL2PIXELS(color7)
                    barcount--;
                }
            }
            else if (vmode == 10)  // VM4, плотность видео-строки 104 байта
            {
                while (barcount > 0)
                {
                    uint16_t bits = pBoard->GetRAMWordView(otraddr);  // читаем слово - выводим 16 пикселей
                    otraddr += 2;
                    uint32_t palc = paladdr + (bits & 15);
                    uint16_t c = GETPALETTEHILO(palc);
                    uint32_t color = Color16Convert(c);
                    FILL4PIXELS(color)
                    palc = paladdr + ((bits >> 4) & 15);
                    c = GETPALETTEHILO(palc);
                    color = Color16Convert(c);
                    FILL4PIXELS(color)
                    palc = paladdr + ((bits >> 8) & 15);
                    c = GETPALETTEHILO(palc);
                    color = Color16Convert(c);
                    FILL4PIXELS(color)
                    palc = paladdr + ((bits >> 12) & 15);
                    c = GETPALETTEHILO(palc);
                    color = Color16Convert(c);
                    FILL4PIXELS(color)
                    barcount--;
                }
            }
            else if (vmode == 11 && !otrpb)  // VM41, плотность видео-строки 104 байта
            {
                while (barcount > 0)
                {
                    uint16_t bits = pBoard->GetRAMWordView(otraddr);  // читаем слово - выводим 16 пикселей
                    otraddr += 2;
                    uint32_t palc0 = (paladdr + (bits & 15));
                    uint16_t c0 = GETPALETTEHILO(palc0);
                    uint32_t color0 = Color16Convert(c0);
                    FILL4PIXELS(color0)
                    uint32_t palc1 = (paladdr + ((bits >> 4) & 15));
                    uint16_t c1 = GETPALETTEHILO(palc1);
                    uint32_t color1 = Color16Convert(c1);
                    FILL4PIXELS(color1)
                    uint32_t palc2 = (paladdr + ((bits >> 8) & 15));
                    uint16_t c2 = GETPALETTEHILO(palc2);
                    uint32_t color2 = Color16Convert(c2);
                    FILL4PIXELS(color2)
                    uint32_t palc3 = (paladdr + ((bits >> 12) & 15));
                    uint16_t c3 = GETPALETTEHILO(palc3);
                    uint32_t color3 = Color16Convert(c3);
                    FILL4PIXELS(color3)
                    barcount--;
                }
            }
            else if (vmode == 11 && otrpb)  // VM8, плотность видео-строки 104 байта
            {
                while (barcount > 0)
                {
                    uint16_t bits = pBoard->GetRAMWordView(otraddr);  // читаем слово - выводим 16 пикселей
                    otraddr += 2;
                    uint32_t palc0 = (paladdr + (bits & 0xff));
                    uint16_t c0 = GETPALETTEHILO(palc0);
                    uint32_t color0 = Color16Convert(c0);
                    FILL8PIXELS(color0)
                    uint32_t palc1 = (paladdr + (bits >> 8));
                    uint16_t c1 = GETPALETTEHILO(palc1);
                    uint32_t color1 = Color16Convert(c1);
                    FILL8PIXELS(color1)
                    barcount--;
                }
            }
            else if (vmode == 13)  // VM2, плотность видео-строки 208 байт
            {
                for (int j = 0; j < barcount * 2; j++)
                {
                    uint16_t bits = pBoard->GetRAMWordView(otraddr);  // читаем слово - выводим 8 пикселей
                    otraddr += 2;
                    uint32_t palc0 = (paladdr + 12 + (bits & 3));
                    uint16_t c0 = GETPALETTEHILO(palc0);
                    uint32_t color0 = Color16Convert(c0);
                    FILL1PIXEL(color0)
                    uint32_t palc1 = (paladdr + 12 + ((bits >> 2) & 3));
                    uint16_t c1 = GETPALETTEHILO(palc1);
                    uint32_t color1 = Color16Convert(c1);
                    FILL1PIXEL(color1)
                    uint32_t palc2 = (paladdr + 12 + ((bits >> 4) & 3));
                    uint16_t c2 = GETPALETTEHILO(palc2);
                    uint32_t color2 = Color16Convert(c2);
                    FILL1PIXEL(color2)
                    uint32_t palc3 = (paladdr + 12 + ((bits >> 6) & 3));
                    uint16_t c3 = GETPALETTEHILO(palc3);
                    uint32_t color3 = Color16Convert(c3);
                    FILL1PIXEL(color3)
                    uint32_t palc4 = (paladdr + 12 + ((bits >> 8) & 3));
                    uint16_t c4 = GETPALETTEHILO(palc4);
                    uint32_t color4 = Color16Convert(c4);
                    FILL1PIXEL(color4)
                    uint32_t palc5 = (paladdr + 12 + ((bits >> 10) & 3));
                    uint16_t c5 = GETPALETTEHILO(palc5);
                    uint32_t color5 = Color16Convert(c5);
                    FILL1PIXEL(color5)
                    uint32_t palc6 = (paladdr + 12 + ((bits >> 12) & 3));
                    uint16_t c6 = GETPALETTEHILO(palc6);
                    uint32_t color6 = Color16Convert(c6);
                    FILL1PIXEL(color6)
                    uint32_t palc7 = (paladdr + 12 + ((bits >> 14) & 3));
                    uint16_t c7 = GETPALETTEHILO(palc7);
                    uint32_t color7 = Color16Convert(c7);
                    FILL1PIXEL(color7)
                }
            }
            else if ((vmode == 14) ||  // VM4, плотность видео-строки 208 байт
                    (vmode == 15 && !otrpb))  // VM41, плотность видео-строки 208 байт
            {
                for (int j = 0; j < barcount * 2; j++)
                {
                    uint16_t bits = pBoard->GetRAMWordView(otraddr);  // читаем слово - выводим 8 пикселей
                    otraddr += 2;
                    uint32_t palc0 = (paladdr + (bits & 15));
                    uint16_t c0 = GETPALETTEHILO(palc0);
                    uint32_t color0 = Color16Convert(c0);
                    FILL2PIXELS(color0)
                    uint32_t palc1 = (paladdr + ((bits >> 4) & 15));
                    uint16_t c1 = GETPALETTEHILO(palc1);
                    uint32_t color1 = Color16Convert(c1);
                    FILL2PIXELS(color1)
                    uint32_t palc2 = (paladdr + ((bits >> 8) & 15));
                    uint16_t c2 = GETPALETTEHILO(palc2);
                    uint32_t color2 = Color16Convert(c2);
                    FILL2PIXELS(color2)
                    uint32_t palc3 = (paladdr + ((bits >> 12) & 15));
                    uint16_t c3 = GETPALETTEHILO(palc3);
                    uint32_t color3 = Color16Convert(c3);
                    FILL2PIXELS(color3)
                }
            }
            else if (vmode == 15 && otrpb)  // VM8, плотность видео-строки 208 байт
            {
                while (barcount > 0)
                {
                    uint16_t bits0 = pBoard->GetRAMWordView(otraddr);  // читаем слово - выводим 8 пикселей
                    otraddr += 2;
                    uint32_t palc0 = (paladdr + (bits0 & 0xff));
                    uint16_t c0 = GETPALETTEHILO(palc0);
                    uint32_t color0 = Color16Convert(c0);
                    FILL4PIXELS(color0)
                    uint32_t palc1 = (paladdr + (bits0 >> 8));
                    uint16_t c1 = GETPALETTEHILO(palc1);
                    uint32_t color1 = Color16Convert(c1);
                    FILL4PIXELS(color1)
                    uint16_t bits1 = pBoard->GetRAMWordView(otraddr);  // читаем слово - выводим 8 пикселей
                    otraddr += 2;
                    uint32_t palc2 = (paladdr + (bits1 & 0xff));
                    uint16_t c2 = GETPALETTEHILO(palc2);
                    uint32_t color2 = Color16Convert(c2);
                    FILL4PIXELS(color2)
                    uint32_t palc3 = (paladdr + (bits1 >> 8));
                    uint16_t c3 = GETPALETTEHILO(palc3);
                    uint32_t color3 = Color16Convert(c3);
                    FILL4PIXELS(color3)
                    barcount--;
                }
            }
            else //if (vmode == 12)  // VM1, плотность видео-строки 208 байт - запрещенный режим
            {
                //NOTE: Как выяснилось, берутся только чётные биты из строки в 208 байт
                uint16_t pal14hi = pBoard->GetRAMWordView(paladdr + 14);
                uint16_t pal14lo = pBoard->GetRAMWordView(paladdr + 14 + 256);
                uint32_t color0 = Color16Convert((uint16_t)((pal14hi & 0xff) << 8 | (pal14lo & 0xff)));
                uint32_t color1 = Color16Convert((uint16_t)((pal14hi & 0xff00) | (pal14lo & 0xff00) >> 8));
                while (barcount > 0)
                {
                    uint16_t bits = pBoard->GetRAMWordView(otraddr);
                    otraddr += 2;
                    for (uint16_t k = 0; k < 8; k++)
                    {
                        uint32_t color = (bits & 2) ? color1 : color0;
                        FILL1PIXEL(color)
                        bits = bits >> 2;
                    }
                    bits = pBoard->GetRAMWordView(otraddr);
                    otraddr += 2;
                    for (uint16_t k = 0; k < 8; k++)
                    {
                        uint32_t color = (bits & 2) ? color1 : color0;
                        FILL1PIXEL(color)
                        bits = bits >> 2;
                    }
                    barcount--;
                }
            }

            if (hasBorder)  // Бордюр в конце отрезка, цвета по пикселям: AAAAAAAAABBCCCCC
            {
                // Цвет бордюра следующего отрезка (дескриптор следующего отрезка ещё не прочитан)
                uint16_t nexthi = pBoard->GetRAMWordView(lineaddr + 2);
                uint32_t colorn = GetSegmentBorderColor(pBoard, GetSegmentPaletteAddr(nexthi, tapaddr));
                FILL8PIXELS(colorb)  FILL1PIXEL(colorb)
                FILL2PIXELS(colorBorder)
                FILL4PIXELS(colorn)  FILL1PIXEL(colorn)
                bar--;
            }
            if (bar <= 0) break;
        }

        (*lineCallback)((uint32_t*)pImageBits, linebits, line);
    }
}

// 1/2 part of "a" plus 1/2 part of "b"
#define AVERAGERGB(a, b)  ( (((a) & 0xfefefeffUL) + ((b) & 0xfefefeffUL)) >> 1 )

// 1/4 part of "a" plus 3/4 parts of "b"
#define AVERAGERGB13(a, b)  ( ((a) == (b)) ? a : (((a) & 0xfcfcfcffUL) >> 2) + ((b) - (((b) & 0xfcfcfcffUL) >> 2)) )

void CALLBACK PrepareScreenLine416x300(uint32_t* pImageBits, const uint32_t* pLineBits, int line)
{
    uint32_t* pBits = pImageBits + (300 - 1 - line) * 416;
    for (int x = 0; x < 832; x += 2)
    {
        uint32_t color1 = *pLineBits++;
        uint32_t color2 = *pLineBits++;
        uint32_t color = AVERAGERGB(color1, color2);
        *pBits++ = color;
    }
}

void CALLBACK PrepareScreenLine624x450(uint32_t* pImageBits, const uint32_t* pLineBits, int line)
{
    bool even = (line & 1) == 0;
    uint32_t* pBits = pImageBits + (450 - 1 - line / 2 * 3) * 624;
    if (!even)
        pBits -= 624 * 2;

    uint32_t* p = pBits;
    for (int x = 0; x < 832; x += 4)  // x0.75 - mapping every 4 pixels into 3 pixels
    {
        uint32_t color1 = *pLineBits++;
        uint32_t color2 = *pLineBits++;
        uint32_t color3 = *pLineBits++;
        uint32_t color4 = *pLineBits++;
        *p++ = AVERAGERGB13(color2, color1);
        *p++ = AVERAGERGB(color2, color3);
        *p++ = AVERAGERGB13(color3, color4);
    }

    if (!even)  // odd line
    {
        uint32_t* pBits1 = pBits;
        uint32_t* pBits12 = pBits1 + 624;
        uint32_t* pBits2 = pBits12 + 624;
        for (int x = 0; x < 624; x++)
        {
            uint32_t color1 = *pBits1++;
            uint32_t color2 = *pBits2++;
            uint32_t color12 = AVERAGERGB(color1, color2);
            *pBits12++ = color12;
        }
    }
}

void CALLBACK PrepareScreenLine832x600(uint32_t* pImageBits, const uint32_t* pLineBits, int line)
{
    uint32_t* pBits = pImageBits + (300 - 1 - line) * 832 * 2;
    memcpy(pBits, pLineBits, sizeof(uint32_t) * 832);
    pBits += 832;
    memcpy(pBits, pLineBits, sizeof(uint32_t) * 832);
}

void CALLBACK PrepareScreenLine1040x750(uint32_t* pImageBits, const uint32_t* pLineBits, int line)
{
    bool even = (line & 1) == 0;
    uint32_t* pBits = pImageBits + (750 - 1 - line / 2 * 5) * 1040;
    if (!even)
        pBits -= 1040 * 3;

    uint32_t* p = pBits;
    for (int x = 0; x < 832; x += 4)  // x1.25 - mapping every 4 pixels into 5 pixels
    {
        uint32_t color1 = *pLineBits++;
        uint32_t color2 = *pLineBits++;
        uint32_t color3 = *pLineBits++;
        uint32_t color4 = *pLineBits++;
        *p++ = color1;
        *p++ = AVERAGERGB13(color1, color2);
        *p++ = AVERAGERGB(color2, color3);
        *p++ = AVERAGERGB13(color4, color3);
        *p++ = color4;
    }

    memcpy(pBits - 1040, pBits, sizeof(uint32_t) * 1040);

    if (!even)  // odd line
    {
        uint32_t* pBits1 = pBits;
        uint32_t* pBits12 = pBits1 + 1040;
        uint32_t* pBits2 = pBits12 + 1040;
        for (int x = 0; x < 1040; x++)
        {
            uint32_t color1 = *pBits1++;
            uint32_t color2 = *pBits2++;
            uint32_t color12 = AVERAGERGB(color1, color2);
            *pBits12++ = color12;
        }
    }
}

void CALLBACK PrepareScreenLine1248x900(uint32_t* pImageBits, const uint32_t* pLineBits, int line)
{
    uint32_t* pBits = pImageBits + (300 - 1 - line) * 1248 * 3;
    uint32_t* p = pBits;
    for (int x = 0; x < 832 / 2; x++)
    {
        uint32_t color1 = *pLineBits++;
        uint32_t color2 = *pLineBits++;
        uint32_t color12 = AVERAGERGB(color1, color2);
        *p++ = color1;
        *p++ = color12;
        *p++ = color2;
    }

    uint32_t* pBits2 = pBits + 1248;
    memcpy(pBits2, pBits, sizeof(uint32_t) * 1248);
    uint32_t* pBits3 = pBits2 + 1248;
    memcpy(pBits3, pBits, sizeof(uint32_t) * 1248);
}

void CALLBACK PrepareScreenLine1456x1050(uint32_t* pImageBits, const uint32_t* pLineBits, int line)
{
    bool even = (line & 1) == 0;
    uint32_t* pBits = pImageBits + (1050 - 1 - line / 2 * 7) * 1456;
    if (!even)
        pBits -= 1456 * 4;

    uint32_t* p = pBits;
    for (int x = 0; x < 832; x += 4)  // x1.75 - mapping every 4 pixels into 7 pixels
    {
        uint32_t color1 = *pLineBits++;
        uint32_t color2 = *pLineBits++;
        uint32_t color3 = *pLineBits++;
        uint32_t color4 = *pLineBits++;
        *p++ = color1;
        *p++ = AVERAGERGB(color1, color2);
        *p++ = color2;
        *p++ = AVERAGERGB(color2, color3);
        *p++ = color3;
        *p++ = AVERAGERGB(color3, color4);
        *p++ = color4;
    }

    // x3.5 vertically - each source line occupies 3 rows, duplicated
    memcpy(pBits - 1456, pBits, sizeof(uint32_t) * 1456);
    memcpy(pBits - 1456 * 2, pBits, sizeof(uint32_t) * 1456);

    if (!even)  // odd line - blend with the even line's row to fill the gap row between them
    {
        uint32_t* pBits1 = pBits;
        uint32_t* pBits12 = pBits1 + 1456;
        uint32_t* pBits2 = pBits12 + 1456;
        for (int x = 0; x < 1456; x++)
        {
            uint32_t color1 = *pBits1++;
            uint32_t color2 = *pBits2++;
            uint32_t color12 = AVERAGERGB(color1, color2);
            *pBits12++ = color12;
        }
    }
}

void CALLBACK PrepareScreenLine1664x1200(uint32_t* pImageBits, const uint32_t* pLineBits, int line)
{
    uint32_t* pBits = pImageBits + (300 - 1 - line) * 1664 * 4;
    uint32_t* p0 = pBits;
    uint32_t* p1 = p0 + 1664;
    uint32_t* p2 = p1 + 1664;
    uint32_t* p3 = p2 + 1664;
    for (int x = 0; x < 832; x++)
    {
        uint32_t color1 = *pLineBits++;
        *p0++ = color1;  *p0++ = color1;
        *p1++ = color1;  *p1++ = color1;
        *p2++ = color1;  *p2++ = color1;
        *p3++ = color1;  *p3++ = color1;
    }
}


//////////////////////////////////////////////////////////////////////
//
// Emulator image format - see CMotherboard::SaveToImage()
// Image header format (32 bytes):
//   4 bytes        NEON_IMAGE_HEADER1
//   4 bytes        NEON_IMAGE_HEADER2
//   4 bytes        NEON_IMAGE_VERSION
//   4 bytes        state size = 20K + 4096 KB
//   4 bytes        NEON uptime
//   4 bytes        state body compressed size
//   8 bytes        RESERVED

bool Emulator_SaveImage(LPCTSTR sFilePath)
{
    // Create file
    HANDLE hFile = CreateFile(sFilePath,
            GENERIC_WRITE, FILE_SHARE_READ, nullptr,
            CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile == INVALID_HANDLE_VALUE)
    {
        AlertWarning(_T("Failed to save image file."));
        return false;
    }

    // Allocate memory: 20KB + virtual RAM size
    const uint32_t stateSize = 20480 + 4096 * 1024;
    uint8_t* pImage = (uint8_t*) ::calloc(stateSize, 1);
    // Prepare header
    uint32_t* pHeader = (uint32_t*) pImage;
    pHeader[0] = NEONIMAGE_HEADER1;
    pHeader[1] = NEONIMAGE_HEADER2;
    pHeader[2] = NEONIMAGE_VERSION;
    pHeader[3] = stateSize;
    pHeader[4] = m_dwEmulatorUptime;
    // Store emulator state to the image
    g_pBoard->SaveToImage(pImage);

    // Compress the state body
    int compressSize = (int)stateSize - 32;
    int compressBufferSize = LZ4_COMPRESSBOUND(compressSize);
    void* pCompressBuffer = ::calloc(compressBufferSize, 1);
    int compressedSize = LZ4_compress_default(
            (const char*)(pImage + 32), (char*)pCompressBuffer, compressSize, compressBufferSize);
    if (compressedSize == 0)
    {
        AlertWarning(_T("Failed to compress the emulator state."));
        return false;
    }

    pHeader[5] = (uint32_t)compressedSize;

    // Save header to the file
    DWORD dwBytesWritten = 0;
    WriteFile(hFile, pImage, 32, &dwBytesWritten, nullptr);
    if (dwBytesWritten != 32)
    {
        AlertWarning(_T("Failed to write the emulator state."));
        return false;
    }

    // Save compressed state body to the file
    WriteFile(hFile, pCompressBuffer, compressedSize, &dwBytesWritten, nullptr);
    if (dwBytesWritten != (DWORD)compressedSize)
    {
        AlertWarning(_T("Failed to write the emulator state."));
        return false;
    }

    // Free memory, close file
    ::free(pImage);
    ::free(pCompressBuffer);
    CloseHandle(hFile);

    return true;
}

bool Emulator_LoadImage(LPCTSTR sFilePath)
{
    // Open file
    HANDLE hFile = CreateFile(sFilePath,
            GENERIC_READ, FILE_SHARE_READ, nullptr,
            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile == INVALID_HANDLE_VALUE)
    {
        AlertWarning(_T("Failed to load image file."));
        return false;
    }

    // Read header
    uint32_t bufHeader[32 / sizeof(uint32_t)];
    DWORD dwBytesRead = 0;
    ReadFile(hFile, bufHeader, 32, &dwBytesRead, nullptr);
    if (dwBytesRead != 32)
    {
        AlertWarning(_T("Failed to load the emulator state."));
        return false;
    }

    //TODO: Check version and size

    int compressedSize = (int)bufHeader[5];
    void* pCompressBuffer = ::calloc(compressedSize, 1);

    // Read image
    dwBytesRead = 0;
    ReadFile(hFile, pCompressBuffer, compressedSize, &dwBytesRead, nullptr);
    CloseHandle(hFile);
    if (dwBytesRead != (DWORD)compressedSize)
    {
        AlertWarning(_T("Failed to load the emulator state."));
        ::free(pCompressBuffer);
        return false;
    }

    uint32_t stateSize = bufHeader[3];
    if (stateSize != 20480 + 4096 * 1024)
    {
        AlertWarning(_T("Failed to load the emulator state: invalid state size."));
        ::free(pCompressBuffer);
        return false;
    }

    // Decompress the state body
    uint8_t* pImage = (uint8_t*) ::calloc(stateSize, 1);
    int decompressedSize = LZ4_decompress_safe(
            (const char*)pCompressBuffer, (char*)(pImage + 32), compressedSize, (int)stateSize - 32);
    if (decompressedSize <= 0)
    {
        AlertWarning(_T("Failed to decompress the emulator state."));
        ::free(pCompressBuffer);
        ::free(pImage);
        return false;
    }
    memcpy(pImage, bufHeader, 32);

    // Restore emulator state from the image
    g_pBoard->LoadFromImage(pImage);
    Emulator_ClearHistory();

    m_dwEmulatorUptime = bufHeader[4];

    // Free memory, close file
    ::free(pCompressBuffer);
    ::free(pImage);

    // Board configuration is restored from the state image
    Settings_SetConfiguration(g_pBoard->GetConfiguration());

    return true;
}


//////////////////////////////////////////////////////////////////////

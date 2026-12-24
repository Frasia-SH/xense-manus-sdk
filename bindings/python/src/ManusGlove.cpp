#include "ManusGlove.hpp"
#include <time.h>

#include <chrono>
#include <algorithm>
#include <cctype>
#include <cstring>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace manus_glove
{

std::atomic<ManusGlove*> ManusGlove::s_Instance{nullptr};

namespace
{
std::string ToLower(std::string p_Value)
{
    std::transform(p_Value.begin(), p_Value.end(), p_Value.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return p_Value;
}

bool ContainsAnyDiagnosticKeyword(const std::string& p_Value)
{
    const std::string t_Lower = ToLower(p_Value);
    return t_Lower.find("dongle") != std::string::npos
           || t_Lower.find("stall") != std::string::npos
           || t_Lower.find("license") != std::string::npos
           || t_Lower.find("version") != std::string::npos
           || t_Lower.find("sanity") != std::string::npos
           || t_Lower.find("glove") != std::string::npos
           || t_Lower.find("disconnect") != std::string::npos
           || t_Lower.find("error") != std::string::npos
           || t_Lower.find("warn") != std::string::npos;
}

const char* LogSeverityName(LogSeverity p_Severity)
{
    switch (p_Severity)
    {
    case LogSeverity::LogSeverity_Debug:
        return "debug";
    case LogSeverity::LogSeverity_Info:
        return "info";
    case LogSeverity::LogSeverity_Warn:
        return "warn";
    case LogSeverity::LogSeverity_Error:
        return "error";
    default:
        return "unknown";
    }
}

const char* SystemMessageTypeName(SystemMessageType p_Type)
{
    switch (p_Type)
    {
    case SystemMessageType::SystemMessageType_LibDebugReplugDongle:
        return "LibDebugReplugDongle";
    case SystemMessageType::SystemMessageType_LibDebugRxStall:
        return "LibDebugRxStall";
    case SystemMessageType::SystemMessageType_LibDebugTxStall:
        return "LibDebugTxStall";
    case SystemMessageType::SystemMessageType_SessionRefusedDueToLicenseIssue:
        return "SessionRefusedDueToLicenseIssue";
    case SystemMessageType::SystemMessageType_SessionConnectionVersionMismatch:
        return "SessionConnectionVersionMismatch";
    case SystemMessageType::SystemMessageType_DeprecatedLicense:
        return "DeprecatedLicense";
    case SystemMessageType::SystemMessageType_GloveSanityErrorPSOCInit:
        return "GloveSanityErrorPSOCInit";
    case SystemMessageType::SystemMessageType_GloveSanityErrorQCBatV:
        return "GloveSanityErrorQCBatV";
    case SystemMessageType::SystemMessageType_GloveSanityErrorQCLRACalib:
        return "GloveSanityErrorQCLRACalib";
    case SystemMessageType::SystemMessageType_GloveSanityErrorQCFlexInit:
        return "GloveSanityErrorQCFlexInit";
    case SystemMessageType::SystemMessageType_GloveSanityErrorQCIMUInit:
        return "GloveSanityErrorQCIMUInit";
    case SystemMessageType::SystemMessageType_GloveSanityErrorQCIMUCalib:
        return "GloveSanityErrorQCIMUCalib";
    case SystemMessageType::SystemMessageType_GloveSanityErrorQCID:
        return "GloveSanityErrorQCID";
    case SystemMessageType::SystemMessageType_GloveSanityErrorQCInterCPU:
        return "GloveSanityErrorQCInterCPU";
    default:
        return nullptr;
    }
}

int SideFromString(const std::string& p_Side)
{
    if (p_Side == "left" || p_Side == "Left" || p_Side == "L")
        return Side::Side_Left;
    if (p_Side == "right" || p_Side == "Right" || p_Side == "R")
        return Side::Side_Right;
    return Side::Side_Invalid;
}

GloveStartupStatus StartupStatusFromGlove(const GloveLandscapeData& p_Glove)
{
    GloveStartupStatus t_Status;
    t_Status.id = p_Glove.id;
    t_Status.dongleId = p_Glove.dongleID;
    t_Status.batteryPercentage = p_Glove.batteryPercentage;
    t_Status.transmissionStrength = p_Glove.transmissionStrength;
    t_Status.pairedState = static_cast<int>(p_Glove.pairedState);
    t_Status.excluded = p_Glove.excluded;
    t_Status.valid = true;
    return t_Status;
}

void PrintGloveStartupStatus(const char* p_Label, const GloveStartupStatus& p_Status)
{
    std::cout << "[manus_glove] " << p_Label << ": ";
    if (!p_Status.valid)
    {
        std::cout << "not detected" << std::endl;
        return;
    }

    std::cout << "id=" << p_Status.id
              << " dongle=" << p_Status.dongleId
              << " battery=" << p_Status.batteryPercentage << "%"
              << " tx=" << p_Status.transmissionStrength
              << " paired_state=" << p_Status.pairedState
              << " excluded=" << (p_Status.excluded ? "true" : "false")
              << std::endl;
}
} // namespace

ManusGlove::ManusGlove()
{
    m_StartTime = std::chrono::steady_clock::now();
}

ManusGlove::~ManusGlove()
{
    Disconnect();
}

bool ManusGlove::Connect(const std::string& p_Mode, bool p_WorldCoordinates, int p_TimeoutSeconds)
{
    std::lock_guard<std::mutex> t_LifecycleLock(m_LifecycleMutex);
    if (m_StopRequested.load())
        return false;
    if (p_Mode != "integrated" && p_Mode != "local" && p_Mode != "remote")
        throw std::invalid_argument("Manus mode must be integrated, local, or remote");
    if (m_Connected)
        return true;

    ManusGlove* expected = nullptr;
    if (!s_Instance.compare_exchange_strong(expected, this))
    {
        m_LastConnectionError = "Manus SDK already has an active connection";
        return false;
    }
    m_LastConnectionError.clear();
    bool success = InitializeSdk(p_Mode, p_WorldCoordinates);
    if (success && !m_StopRequested)
    {
        if (m_Integrated)
        {
            // The 3.1.1 CoreLite implementation starts its embedded session in
            // ConnectToHost. Its host list contains a single synthetic entry.
            ManusHost host{};
            ManusHost_Init(&host);
            success = CheckConnectionStep("CoreSdk_ConnectToHost (integrated)", CoreSdk_ConnectToHost(host));
        }
        else
            success = ConnectToFirstHost(p_Mode == "local", p_TimeoutSeconds);
    }
    if (success && !m_StopRequested)
    {
        CoreSdk_SetRawSkeletonHandMotion(HandMotion::HandMotion_Auto);
        m_WorldCoordinates = p_WorldCoordinates;
        m_Connected = true;
        WaitForStartupDiagnostics(3);
        if (IsConnected())
        {
            PrintStartupDiagnostics();
            return true;
        }
    }
    if (m_LastConnectionError.empty())
        m_LastConnectionError = "connection interrupted";
    m_Connected = false;
    if (m_Initialized)
        CoreSdk_ShutDown();
    m_Initialized = false;
    ClearCachedData();
    s_Instance = nullptr;
    return false;
}

bool ManusGlove::CheckConnectionStep(const char* step, SDKReturnCode result)
{
    if (result == SDKReturnCode::SDKReturnCode_Success)
        return true;
    m_LastConnectionError = std::string(step) + " code=" + std::to_string(static_cast<int>(result));
    return false;
}

std::string ManusGlove::GetLastConnectionError()
{
    std::lock_guard<std::mutex> lock(m_LifecycleMutex);
    return m_LastConnectionError;
}

bool ManusGlove::InitializeSdk(const std::string& p_Mode, bool p_WorldCoordinates)
{
    m_Integrated = (p_Mode == "integrated");
    SDKReturnCode t_Init = m_Integrated ? CoreSdk_InitializeIntegrated()
                                        : CoreSdk_InitializeCore();
    if (!CheckConnectionStep(m_Integrated ? "CoreSdk_InitializeIntegrated" : "CoreSdk_InitializeCore", t_Init))
        return false;
    m_Initialized = true;

    if (!CheckConnectionStep("CoreSdk_RegisterCallbackForOnLog", CoreSdk_RegisterCallbackForOnLog(*OnLogCallback)))
        return false;
    if (!CheckConnectionStep("CoreSdk_RegisterCallbackForOnDisconnect", CoreSdk_RegisterCallbackForOnDisconnect(*OnDisconnectedCallback)))
        return false;
    if (!CheckConnectionStep("CoreSdk_RegisterCallbackForSystemStream", CoreSdk_RegisterCallbackForSystemStream(*OnSystemStreamCallback)))
        return false;
    if (!CheckConnectionStep("CoreSdk_RegisterCallbackForRawSkeletonStream", CoreSdk_RegisterCallbackForRawSkeletonStream(*OnRawSkeletonStreamCallback)))
        return false;
    if (!CheckConnectionStep("CoreSdk_RegisterCallbackForLandscapeStream", CoreSdk_RegisterCallbackForLandscapeStream(*OnLandscapeStreamCallback)))
        return false;
    if (!CheckConnectionStep("CoreSdk_RegisterCallbackForErgonomicsStream", CoreSdk_RegisterCallbackForErgonomicsStream(*OnErgonomicsStreamCallback)))
        return false;

    // Coordinate system: z-up, x-from-viewer, right-handed, meters.
    // p_WorldCoordinates is the plan-A global/local switch and is fixed for the
    // lifetime of this connection.
    CoordinateSystemVUH t_VUH;
    CoordinateSystemVUH_Init(&t_VUH);
    t_VUH.handedness = Side::Side_Right;
    t_VUH.up = AxisPolarity::AxisPolarity_PositiveZ;
    t_VUH.view = AxisView::AxisView_XFromViewer;
    t_VUH.unitScale = 1.0f; // meters

    if (!CheckConnectionStep("CoreSdk_InitializeCoordinateSystemWithVUH", CoreSdk_InitializeCoordinateSystemWithVUH(t_VUH, p_WorldCoordinates)))
        return false;

    return true;
}

bool ManusGlove::ConnectToFirstHost(bool p_LoopbackOnly, int p_TimeoutSeconds)
{
    const auto t_Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(p_TimeoutSeconds);

    do
    {
        if (m_StopRequested.load())
            return false;
        uint32_t count = 0;
        if (CheckConnectionStep("CoreSdk_LookForHosts", CoreSdk_LookForHosts(1, p_LoopbackOnly))
            && CheckConnectionStep("CoreSdk_GetNumberOfAvailableHostsFound", CoreSdk_GetNumberOfAvailableHostsFound(&count)))
        {
            if (count == 0)
                m_LastConnectionError = "no Manus Core hosts found";
            else
            {
                std::vector<ManusHost> hosts(count);
                if (CheckConnectionStep("CoreSdk_GetAvailableHostsFound", CoreSdk_GetAvailableHostsFound(hosts.data(), count))
                    && !m_StopRequested
                    && CheckConnectionStep("CoreSdk_ConnectToHost", CoreSdk_ConnectToHost(hosts.front())))
                {
                    m_LastConnectionError.clear();
                    return true;
                }
            }
        }
        for (int t_Wait = 0; t_Wait < 10 && !m_StopRequested.load(); ++t_Wait)
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
    } while (std::chrono::steady_clock::now() < t_Deadline);

    return false;
}

uint64_t ManusGlove::ElapsedMs() const
{
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::steady_clock::now() - m_StartTime)
                                     .count());
}

void ManusGlove::PushDebugEvent(DebugEvent p_Event)
{
    std::lock_guard<std::mutex> t_Lock(m_DebugMutex);
    p_Event.sequence = ++m_DebugSequence;
    p_Event.timestampMs = ElapsedMs();
    m_DebugEvents.push_back(std::move(p_Event));
    while (m_DebugEvents.size() > kMaxDebugEvents)
        m_DebugEvents.pop_front();
}

std::vector<DebugEvent> ManusGlove::GetDebugEvents(bool p_Clear)
{
    std::lock_guard<std::mutex> t_Lock(m_DebugMutex);
    std::vector<DebugEvent> t_Out(m_DebugEvents.begin(), m_DebugEvents.end());
    if (p_Clear)
        m_DebugEvents.clear();
    return t_Out;
}

void ManusGlove::WaitForStartupDiagnostics(int p_TimeoutSeconds)
{
    const auto t_Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(p_TimeoutSeconds);

    while (!m_StopRequested.load() && std::chrono::steady_clock::now() < t_Deadline)
    {
        bool t_HasLandscape = false;
        bool t_HasAnyGlove = false;
        bool t_HasSkeleton = false;
        bool t_HasErgo = false;

        {
            std::lock_guard<std::mutex> t_Lock(m_LandscapeMutex);
            t_HasLandscape = m_LandscapeReceived;
            t_HasAnyGlove = (m_LeftGloveId != 0 || m_RightGloveId != 0 || m_LandscapeGloveCount > 0);
        }
        {
            std::lock_guard<std::mutex> t_Lock(m_SkeletonMutex);
            t_HasSkeleton = (m_RawSkeletonFrameCount > 0);
        }
        {
            std::lock_guard<std::mutex> t_Lock(m_ErgoMutex);
            t_HasErgo = (m_ErgonomicsFrameCount > 0);
        }

        if (t_HasLandscape && t_HasAnyGlove && t_HasSkeleton && t_HasErgo)
            return;

        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
}

void ManusGlove::PrintStartupDiagnostics()
{
    uint32_t t_LeftId = 0;
    uint32_t t_RightId = 0;
    uint32_t t_GloveCount = 0;
    uint32_t t_DongleCount = 0;
    bool t_LandscapeReceived = false;
    GloveStartupStatus t_LeftStatus;
    GloveStartupStatus t_RightStatus;
    bool t_LeftSkeletonValid = false;
    bool t_RightSkeletonValid = false;
    uint64_t t_SkeletonFrames = 0;
    bool t_LeftErgoValid = false;
    bool t_RightErgoValid = false;
    uint64_t t_ErgoFrames = 0;

    {
        std::lock_guard<std::mutex> t_Lock(m_LandscapeMutex);
        t_LeftId = m_LeftGloveId;
        t_RightId = m_RightGloveId;
        t_GloveCount = m_LandscapeGloveCount;
        t_DongleCount = m_LandscapeDongleCount;
        t_LandscapeReceived = m_LandscapeReceived;
        t_LeftStatus = m_LeftStartupStatus;
        t_RightStatus = m_RightStartupStatus;
    }
    {
        std::lock_guard<std::mutex> t_Lock(m_SkeletonMutex);
        t_LeftSkeletonValid = m_LeftSkeleton.valid;
        t_RightSkeletonValid = m_RightSkeleton.valid;
        t_SkeletonFrames = m_RawSkeletonFrameCount;
    }
    {
        std::lock_guard<std::mutex> t_Lock(m_ErgoMutex);
        t_LeftErgoValid = m_LeftErgoValid;
        t_RightErgoValid = m_RightErgoValid;
        t_ErgoFrames = m_ErgonomicsFrameCount;
    }

    std::cout << "[manus_glove] SDK connected"
              << " mode=" << (m_Integrated ? "integrated" : "core")
              << " coordinates=" << (m_WorldCoordinates ? "world" : "local")
              << std::endl;
    std::cout << "[manus_glove] landscape="
              << (t_LandscapeReceived ? "received" : "not received")
              << " gloves=" << t_GloveCount
              << " dongles=" << t_DongleCount
              << " left_id=" << t_LeftId
              << " right_id=" << t_RightId
              << std::endl;
    PrintGloveStartupStatus("left", t_LeftStatus);
    PrintGloveStartupStatus("right", t_RightStatus);
    std::cout << "[manus_glove] first frames: skeleton="
              << (t_SkeletonFrames > 0 ? "yes" : "no")
              << " (left=" << (t_LeftSkeletonValid ? "yes" : "no")
              << ", right=" << (t_RightSkeletonValid ? "yes" : "no")
              << "), ergonomics=" << (t_ErgoFrames > 0 ? "yes" : "no")
              << " (left=" << (t_LeftErgoValid ? "yes" : "no")
              << ", right=" << (t_RightErgoValid ? "yes" : "no")
              << ")"
              << std::endl;
    std::cout.flush();
}

void ManusGlove::Disconnect()
{
    RequestDisconnect();
    std::lock_guard<std::mutex> t_LifecycleLock(m_LifecycleMutex);
    m_Connected = false;
    if (m_Initialized)
    {
        CoreSdk_ShutDown();
        m_Initialized = false;
        s_Instance = nullptr;
    }
    ClearCachedData();
    m_StopRequested = false;
}

void ManusGlove::ClearCachedData()
{
    {
        std::lock_guard<std::mutex> t_LandscapeLock(m_LandscapeMutex);
        m_LeftGloveId = 0;
        m_RightGloveId = 0;
        m_LandscapeGloveCount = 0;
        m_LandscapeDongleCount = 0;
        m_LandscapeReceived = false;
        m_LeftStartupStatus = GloveStartupStatus{};
        m_RightStartupStatus = GloveStartupStatus{};
    }
    {
        std::lock_guard<std::mutex> t_SkelLock(m_SkeletonMutex);
        m_LeftSkeleton = SkeletonSnapshot{};
        m_RightSkeleton = SkeletonSnapshot{};
        m_RawSkeletonFrameCount = 0;
    }
    {
        std::lock_guard<std::mutex> t_EventLock(m_SkeletonEventsMutex);
        m_SkeletonEvents.clear();
    }
    {
        std::lock_guard<std::mutex> t_ErgoLock(m_ErgoMutex);
        m_LeftErgo = {};
        m_RightErgo = {};
        m_LeftErgoValid = false;
        m_RightErgoValid = false;
        m_ErgonomicsFrameCount = 0;
    }
}

uint32_t ManusGlove::GloveIdForSide(int p_Side)
{
    std::lock_guard<std::mutex> t_Lock(m_LandscapeMutex);
    if (p_Side == Side::Side_Left)
        return m_LeftGloveId;
    if (p_Side == Side::Side_Right)
        return m_RightGloveId;
    return 0;
}

uint32_t ManusGlove::GetGloveId(const std::string& p_Side)
{
    return GloveIdForSide(SideFromString(p_Side));
}

int ManusGlove::VibrateFingers(const std::string& p_Side, const std::array<float, 5>& p_Powers)
{
    std::lock_guard<std::mutex> t_LifecycleLock(m_LifecycleMutex);
    const uint32_t t_GloveId = GetGloveId(p_Side);
    if (!m_Connected || t_GloveId == 0)
        return -1;
    for (float t_Power : p_Powers)
    {
        if (!std::isfinite(t_Power) || t_Power < 0.0f || t_Power > 1.0f)
            return -3;
    }
    const SDKReturnCode t_Result = CoreSdk_VibrateFingersForGlove(t_GloveId, p_Powers.data());
    return t_Result == SDKReturnCode::SDKReturnCode_Success ? 1 : -2;
}

// ------------------------------------------------------------------------------------------------
// Callbacks (SDK threads). They only touch C++ members under mutexes — no Python interaction.
// ------------------------------------------------------------------------------------------------

void ManusGlove::OnDisconnectedCallback(const ManusHost* const)
{
    ManusGlove* const t_Instance = s_Instance.load();
    if (!t_Instance)
        return;
    t_Instance->m_Connected = false;
    t_Instance->RequestDisconnect();
    t_Instance->ClearCachedData();
    DebugEvent t_Event;
    t_Event.source = "connection";
    t_Event.typeName = "disconnected";
    t_Event.message = "Manus SDK disconnected";
    t_Instance->PushDebugEvent(std::move(t_Event));
}

void ManusGlove::OnLogCallback(LogSeverity p_Severity, const char* const p_Log, uint32_t p_Length)
{
    ManusGlove* const t_Instance = s_Instance.load();
    if (!t_Instance || p_Log == nullptr)
        return;

    std::string t_Message(p_Log, p_Log + p_Length);
    const bool t_IsImportant = p_Severity == LogSeverity::LogSeverity_Warn
                               || p_Severity == LogSeverity::LogSeverity_Error
                               || ContainsAnyDiagnosticKeyword(t_Message);
    if (!t_IsImportant)
        return;

    DebugEvent t_Event;
    t_Event.source = "sdk_log";
    t_Event.severity = static_cast<int>(p_Severity);
    t_Event.severityName = LogSeverityName(p_Severity);
    t_Event.message = std::move(t_Message);
    t_Instance->PushDebugEvent(std::move(t_Event));
}

void ManusGlove::OnSystemStreamCallback(const SystemMessage* const p_SystemMessage)
{
    ManusGlove* const t_Instance = s_Instance.load();
    if (!t_Instance || p_SystemMessage == nullptr)
        return;

    const char* name = SystemMessageTypeName(p_SystemMessage->type);
    if (!name)
        return;

    DebugEvent t_Event;
    t_Event.source = "system";
    t_Event.type = static_cast<int>(p_SystemMessage->type);
    t_Event.typeName = name;
    t_Event.message = p_SystemMessage->infoString;
    t_Event.infoUInt = p_SystemMessage->infoUInt;
    t_Instance->PushDebugEvent(std::move(t_Event));
}

void ManusGlove::OnLandscapeStreamCallback(const Landscape* const p_Landscape)
{
    ManusGlove* const t_Instance = s_Instance.load();
    if (!t_Instance || p_Landscape == nullptr)
        return;

    uint32_t t_Left = 0;
    uint32_t t_Right = 0;
    GloveStartupStatus t_LeftStatus;
    GloveStartupStatus t_RightStatus;
    for (uint32_t i = 0; i < p_Landscape->gloveDevices.gloveCount; i++)
    {
        const GloveLandscapeData& t_Glove = p_Landscape->gloveDevices.gloves[i];
        if (t_Left == 0 && t_Glove.side == Side::Side_Left)
        {
            t_Left = t_Glove.id;
            t_LeftStatus = StartupStatusFromGlove(t_Glove);
        }
        else if (t_Right == 0 && t_Glove.side == Side::Side_Right)
        {
            t_Right = t_Glove.id;
            t_RightStatus = StartupStatusFromGlove(t_Glove);
        }
    }

    std::lock_guard<std::mutex> t_Lock(t_Instance->m_LandscapeMutex);
    if (t_Instance->m_StopRequested.load())
        return;
    t_Instance->m_LeftGloveId = t_Left;
    t_Instance->m_RightGloveId = t_Right;
    t_Instance->m_LandscapeGloveCount = p_Landscape->gloveDevices.gloveCount;
    t_Instance->m_LandscapeDongleCount = p_Landscape->gloveDevices.dongleCount;
    t_Instance->m_LandscapeReceived = true;
    t_Instance->m_LeftStartupStatus = t_LeftStatus;
    t_Instance->m_RightStartupStatus = t_RightStatus;
}

void ManusGlove::OnRawSkeletonStreamCallback(const SkeletonStreamInfo* const p_Info)
{
    ManusGlove* const t_Instance = s_Instance.load();
    if (!t_Instance || p_Info == nullptr)
        return;
    if (t_Instance->m_StopRequested.load() || !t_Instance->m_CaptureEnabled.load())
        return;
    // Explicitly the same Linux clock as Python time.monotonic_ns(), not a
    // std::chrono epoch assumption or a hardware capture timestamp.
    timespec t_Arrival{};
    clock_gettime(CLOCK_MONOTONIC, &t_Arrival);
    const uint64_t t_ArrivalNs = static_cast<uint64_t>(t_Arrival.tv_sec) * 1000000000ULL + t_Arrival.tv_nsec;

    // Resolve side ids once for this callback.
    uint32_t t_LeftId, t_RightId;
    {
        std::lock_guard<std::mutex> t_Lock(t_Instance->m_LandscapeMutex);
        t_LeftId = t_Instance->m_LeftGloveId;
        t_RightId = t_Instance->m_RightGloveId;
    }

    for (uint32_t s = 0; s < p_Info->skeletonsCount; s++)
    {
        RawSkeletonInfo t_SkelInfo;
        if (CoreSdk_GetRawSkeletonInfo(s, &t_SkelInfo) != SDKReturnCode::SDKReturnCode_Success)
            continue;

        std::vector<SkeletonNode> t_Nodes(t_SkelInfo.nodesCount);
        if (t_SkelInfo.nodesCount > 0
            && CoreSdk_GetRawSkeletonData(s, t_Nodes.data(), t_SkelInfo.nodesCount) != SDKReturnCode::SDKReturnCode_Success)
            continue;

        SkeletonSnapshot t_Snap;
        t_Snap.rows = static_cast<int>(t_SkelInfo.nodesCount);
        t_Snap.cols = 10;
        t_Snap.gloveId = t_SkelInfo.gloveId;
        t_Snap.valid = t_SkelInfo.nodesCount > 0;
        t_Snap.hostArrivalNs = static_cast<uint64_t>(t_ArrivalNs);
        t_Snap.sourceTimestampRaw = t_SkelInfo.publishTime.time;
        t_Snap.data.reserve(static_cast<size_t>(t_Snap.rows) * 10);
        t_Snap.nodeIds.reserve(t_SkelInfo.nodesCount);
        for (const SkeletonNode& n : t_Nodes)
        {
            t_Snap.nodeIds.push_back(n.id);
            t_Snap.data.push_back(n.transform.position.x);
            t_Snap.data.push_back(n.transform.position.y);
            t_Snap.data.push_back(n.transform.position.z);
            t_Snap.data.push_back(n.transform.rotation.w);
            t_Snap.data.push_back(n.transform.rotation.x);
            t_Snap.data.push_back(n.transform.rotation.y);
            t_Snap.data.push_back(n.transform.rotation.z);
            t_Snap.data.push_back(n.transform.scale.x);
            t_Snap.data.push_back(n.transform.scale.y);
            t_Snap.data.push_back(n.transform.scale.z);
        }

        // Never assign an unresolved glove to a guessed side.
        const bool t_Right = t_RightId != 0 && t_SkelInfo.gloveId == t_RightId;
        if (!t_Right && !(t_LeftId != 0 && t_SkelInfo.gloveId == t_LeftId))
            continue;
        {
            std::lock_guard<std::mutex> t_Lock(t_Instance->m_SkeletonMutex);
            if (t_Instance->m_StopRequested.load() || !t_Instance->m_CaptureEnabled.load())
                return;
            auto& t_Cache = t_Right ? t_Instance->m_RightSkeleton : t_Instance->m_LeftSkeleton;
            t_Snap.sequence = t_Cache.sequence + 1;
            t_Cache = t_Snap;
            t_Instance->m_RawSkeletonFrameCount++;
        }
        // Diagnostics never wait for the Python drain and never perform I/O.
        if (!t_Instance->m_RecordingEnabled.load())
            continue;
        std::unique_lock<std::mutex> t_EventLock(t_Instance->m_SkeletonEventsMutex, std::try_to_lock);
        if (!t_EventLock.owns_lock())
            t_Instance->m_SkeletonEventsDropped.fetch_add(1);
        else if (!t_Instance->m_RecordingEnabled.load() || t_Instance->m_StopRequested.load()
                 || !t_Instance->m_CaptureEnabled.load())
            continue;
        else if (t_Instance->m_SkeletonEvents.size() >= kMaxSkeletonEvents)
            t_Instance->m_SkeletonEventsDropped.fetch_add(1);
        else
            t_Instance->m_SkeletonEvents.push_back({t_Right ? "right" : "left", std::move(t_Snap)});
    }
}

std::vector<SkeletonEvent> ManusGlove::DrainSkeletonEvents()
{
    std::lock_guard<std::mutex> t_Lock(m_SkeletonEventsMutex);
    std::vector<SkeletonEvent> t_Events;
    t_Events.reserve(m_SkeletonEvents.size());
    while (!m_SkeletonEvents.empty())
    {
        t_Events.push_back(std::move(m_SkeletonEvents.front()));
        m_SkeletonEvents.pop_front();
    }
    return t_Events;
}

void ManusGlove::SetRecordingEnabled(bool enabled)
{
    // Serialized with publication: after disabling returns, no trace producer
    // can append until enabled again. Source cache updates remain active.
    std::lock_guard<std::mutex> lock(m_SkeletonEventsMutex);
    m_RecordingEnabled = enabled;
}

void ManusGlove::SetCaptureEnabled(bool enabled)
{
    // Finish any cache publication already in flight before acknowledging pause.
    std::scoped_lock lock(m_SkeletonMutex, m_SkeletonEventsMutex, m_ErgoMutex);
    m_CaptureEnabled.store(enabled);
}

void ManusGlove::OnErgonomicsStreamCallback(const ErgonomicsStream* const p_Ergo)
{
    ManusGlove* const t_Instance = s_Instance.load();
    if (!t_Instance || p_Ergo == nullptr || !t_Instance->m_CaptureEnabled.load())
        return;

    uint32_t t_LeftId, t_RightId;
    {
        std::lock_guard<std::mutex> t_Lock(t_Instance->m_LandscapeMutex);
        t_LeftId = t_Instance->m_LeftGloveId;
        t_RightId = t_Instance->m_RightGloveId;
    }

    std::lock_guard<std::mutex> t_Lock(t_Instance->m_ErgoMutex);
    if (t_Instance->m_StopRequested.load() || !t_Instance->m_CaptureEnabled.load())
        return;
    t_Instance->m_ErgonomicsFrameCount++;
    for (uint32_t i = 0; i < p_Ergo->dataCount; i++)
    {
        const ErgonomicsData& t_Data = p_Ergo->data[i];
        if (t_Data.isUserID)
            continue;

        if (t_RightId != 0 && t_Data.id == t_RightId)
        {
            std::memcpy(t_Instance->m_RightErgo.data(), t_Data.data, sizeof(t_Data.data));
            t_Instance->m_RightErgoValid = true;
        }
        else if (t_LeftId != 0 && t_Data.id == t_LeftId)
        {
            std::memcpy(t_Instance->m_LeftErgo.data(), t_Data.data, sizeof(t_Data.data));
            t_Instance->m_LeftErgoValid = true;
        }
    }
}

// ------------------------------------------------------------------------------------------------
// Pull-side getters (called from Python).
// ------------------------------------------------------------------------------------------------

SkeletonSnapshot ManusGlove::GetRawSkeleton(const std::string& p_Side)
{
    const int t_Side = SideFromString(p_Side);
    std::lock_guard<std::mutex> t_Lock(m_SkeletonMutex);
    if (t_Side == Side::Side_Right)
        return m_RightSkeleton;
    return m_LeftSkeleton;
}

std::array<float, ErgonomicsDataType_MAX_SIZE> ManusGlove::GetErgonomics()
{
    std::array<float, ErgonomicsDataType_MAX_SIZE> t_Out{};
    std::lock_guard<std::mutex> t_Lock(m_ErgoMutex);
    // Left half [0..19] from the left glove, right half [20..39] from the right glove.
    const int t_Half = ErgonomicsDataType_MAX_SIZE / 2;
    if (m_LeftErgoValid)
        std::copy(m_LeftErgo.begin(), m_LeftErgo.begin() + t_Half, t_Out.begin());
    if (m_RightErgoValid)
        std::copy(m_RightErgo.begin() + t_Half, m_RightErgo.end(), t_Out.begin() + t_Half);
    return t_Out;
}

std::vector<NodeInfoOut> ManusGlove::GetNodeInfo(const std::string& p_Side)
{
    std::lock_guard<std::mutex> t_LifecycleLock(m_LifecycleMutex);
    std::vector<NodeInfoOut> t_Out;
    if (!m_Connected)
        return t_Out;
    const uint32_t t_GloveId = GloveIdForSide(SideFromString(p_Side));
    if (t_GloveId == 0)
        return t_Out;

    uint32_t t_NodeCount = 0;
    if (CoreSdk_GetRawSkeletonNodeCount(t_GloveId, t_NodeCount) != SDKReturnCode::SDKReturnCode_Success
        || t_NodeCount == 0)
        return t_Out;

    std::vector<NodeInfo> t_Info(t_NodeCount);
    if (CoreSdk_GetRawSkeletonNodeInfoArray(t_GloveId, t_Info.data(), t_NodeCount) != SDKReturnCode::SDKReturnCode_Success)
        return t_Out;

    t_Out.reserve(t_NodeCount);
    for (const NodeInfo& n : t_Info)
    {
        NodeInfoOut o;
        o.nodeId = n.nodeId;
        o.parentId = n.parentId;
        o.chainType = static_cast<int>(n.chainType);
        o.side = static_cast<int>(n.side);
        o.fingerJointType = static_cast<int>(n.fingerJointType);
        t_Out.push_back(o);
    }
    return t_Out;
}

int ManusGlove::SetCalibration(const std::string& p_Side, const std::vector<uint8_t>& p_Bytes)
{
    std::lock_guard<std::mutex> t_LifecycleLock(m_LifecycleMutex);
    if (!m_Connected)
        return -1;

    const uint32_t t_GloveId = GloveIdForSide(SideFromString(p_Side));
    if (t_GloveId == 0 || p_Bytes.empty())
        return -1;

    SetGloveCalibrationReturnCode t_Result = SetGloveCalibrationReturnCode_Error;
    SDKReturnCode t_Sdk = CoreSdk_SetGloveCalibration(
        t_GloveId,
        const_cast<unsigned char*>(p_Bytes.data()),
        static_cast<uint32_t>(p_Bytes.size()),
        &t_Result);

    if (t_Sdk != SDKReturnCode::SDKReturnCode_Success)
        return -2;
    return static_cast<int>(t_Result);
}

} // namespace manus_glove

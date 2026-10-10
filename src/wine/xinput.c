/*
 * Drop-in XInput DLL for Wine. Instead of talking to hardware it reads the
 * controller state that gipbridged publishes in a shared file, so Windows
 * games see controllers that macOS itself cannot drive.
 *
 * Built three times (xinput1_4, xinput1_3, xinput9_1_0) from this source.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <xinput.h>

#include "gipbridge.h"

#define HEARTBEAT_TIMEOUT_MS 1500
#define RETRY_OPEN_MS        1000

static struct gipb_shm *volatile shared;
static volatile LONG enabled = TRUE;
static ULONGLONG last_open_attempt;
static uint32_t last_heartbeat;
static ULONGLONG heartbeat_changed_at;

/* Under Wine, translate the Unix path the daemon uses into a DOS path. */
static BOOL state_file_path(WCHAR *out, DWORD size)
{
    char unix_path[MAX_PATH];
    if (!GetEnvironmentVariableA(GIPB_STATE_ENV, unix_path, sizeof(unix_path)))
        lstrcpyA(unix_path, GIPB_STATE_PATH_UNIX);

    typedef WCHAR *(CDECL *dos_name_fn)(const char *);
    dos_name_fn to_dos = (dos_name_fn)(void *)GetProcAddress(GetModuleHandleA("kernel32.dll"),
                                                             "wine_get_dos_file_name");
    if (to_dos) {
        WCHAR *dos = to_dos(unix_path);
        if (dos) {
            lstrcpynW(out, dos, size);
            HeapFree(GetProcessHeap(), 0, dos);
            return TRUE;
        }
    }
    lstrcpynW(out, GIPB_STATE_PATH_WIN, size);
    return TRUE;
}

static struct gipb_shm *open_shared(void)
{
    struct gipb_shm *s = shared;
    if (s)
        return s;

    ULONGLONG now = GetTickCount64();
    if (last_open_attempt && now - last_open_attempt < RETRY_OPEN_MS)
        return NULL;
    last_open_attempt = now;

    WCHAR path[MAX_PATH];
    if (!state_file_path(path, MAX_PATH))
        return NULL;
    HANDLE file = CreateFileW(path, GENERIC_READ | GENERIC_WRITE,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              NULL, OPEN_EXISTING, 0, NULL);
    if (file == INVALID_HANDLE_VALUE)
        return NULL;
    HANDLE mapping = CreateFileMappingW(file, NULL, PAGE_READWRITE, 0, sizeof(struct gipb_shm), NULL);
    CloseHandle(file);
    if (!mapping)
        return NULL;
    s = MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(struct gipb_shm));
    CloseHandle(mapping);
    if (!s)
        return NULL;

    if (__atomic_load_n(&s->magic, __ATOMIC_ACQUIRE) != GIPB_MAGIC || s->version != GIPB_VERSION) {
        UnmapViewOfFile(s);
        return NULL;
    }
    if (InterlockedCompareExchangePointer((void *volatile *)&shared, s, NULL) != NULL) {
        UnmapViewOfFile(s);
        s = shared;
    }
    return s;
}

static BOOL daemon_alive(struct gipb_shm *s)
{
    uint32_t beat = __atomic_load_n(&s->heartbeat, __ATOMIC_ACQUIRE);
    ULONGLONG now = GetTickCount64();
    if (beat != last_heartbeat || !heartbeat_changed_at) {
        last_heartbeat = beat;
        heartbeat_changed_at = now;
    }
    return now - heartbeat_changed_at < HEARTBEAT_TIMEOUT_MS;
}

static struct gipb_pad *live_pad(DWORD index, struct gipb_pad *snapshot)
{
    if (index >= GIPB_MAX_PADS)
        return NULL;
    struct gipb_shm *s = open_shared();
    if (!s || !daemon_alive(s))
        return NULL;
    struct gipb_pad *pad = &s->pads[index];
    gipb_read(pad, snapshot);
    if (!snapshot->connected)
        return NULL;
    __atomic_add_fetch(&pad->client_polls, 1, __ATOMIC_RELAXED);
    return pad;
}

static DWORD get_state(DWORD index, XINPUT_STATE *state, BOOL with_guide)
{
    struct gipb_pad snap;
    if (!state)
        return ERROR_BAD_ARGUMENTS;
    if (!live_pad(index, &snap))
        return ERROR_DEVICE_NOT_CONNECTED;

    ZeroMemory(state, sizeof(*state));
    state->dwPacketNumber = snap.packet;
    if (!enabled)
        return ERROR_SUCCESS;
    state->Gamepad.wButtons = with_guide ? snap.buttons : (snap.buttons & ~GIPB_GUIDE);
    state->Gamepad.bLeftTrigger = snap.left_trigger;
    state->Gamepad.bRightTrigger = snap.right_trigger;
    state->Gamepad.sThumbLX = snap.lx;
    state->Gamepad.sThumbLY = snap.ly;
    state->Gamepad.sThumbRX = snap.rx;
    state->Gamepad.sThumbRY = snap.ry;
    return ERROR_SUCCESS;
}

static void set_rumble(struct gipb_pad *pad, WORD low, WORD high)
{
    pad->rumble_low = low;
    pad->rumble_high = high;
    __atomic_add_fetch(&pad->rumble_seq, 1, __ATOMIC_RELEASE);
}

DWORD WINAPI XInputGetState(DWORD index, XINPUT_STATE *state)
{
    return get_state(index, state, FALSE);
}

DWORD WINAPI XInputGetStateEx(DWORD index, XINPUT_STATE *state)
{
    return get_state(index, state, TRUE);
}

DWORD WINAPI XInputSetState(DWORD index, XINPUT_VIBRATION *vibration)
{
    struct gipb_pad snap;
    struct gipb_pad *pad = live_pad(index, &snap);
    if (!pad)
        return ERROR_DEVICE_NOT_CONNECTED;
    if (!vibration)
        return ERROR_BAD_ARGUMENTS;
    if (enabled)
        set_rumble(pad, vibration->wLeftMotorSpeed, vibration->wRightMotorSpeed);
    return ERROR_SUCCESS;
}

void WINAPI XInputEnable(BOOL enable)
{
    InterlockedExchange(&enabled, enable ? TRUE : FALSE);
    if (enable)
        return;
    for (DWORD i = 0; i < GIPB_MAX_PADS; i++) {
        struct gipb_pad snap;
        struct gipb_pad *pad = live_pad(i, &snap);
        if (pad)
            set_rumble(pad, 0, 0);
    }
}

static void fill_capabilities(XINPUT_CAPABILITIES *caps)
{
    ZeroMemory(caps, sizeof(*caps));
    caps->Type = XINPUT_DEVTYPE_GAMEPAD;
    caps->SubType = XINPUT_DEVSUBTYPE_GAMEPAD;
    caps->Gamepad.wButtons = 0xf3ff;
    caps->Gamepad.bLeftTrigger = 0xff;
    caps->Gamepad.bRightTrigger = 0xff;
    caps->Gamepad.sThumbLX = (SHORT)0xffc0;
    caps->Gamepad.sThumbLY = (SHORT)0xffc0;
    caps->Gamepad.sThumbRX = (SHORT)0xffc0;
    caps->Gamepad.sThumbRY = (SHORT)0xffc0;
    caps->Vibration.wLeftMotorSpeed = 0xff;
    caps->Vibration.wRightMotorSpeed = 0xff;
}

DWORD WINAPI XInputGetCapabilities(DWORD index, DWORD flags, XINPUT_CAPABILITIES *caps)
{
    struct gipb_pad snap;
    (void)flags;
    if (!caps)
        return ERROR_BAD_ARGUMENTS;
    if (!live_pad(index, &snap))
        return ERROR_DEVICE_NOT_CONNECTED;
    fill_capabilities(caps);
    return ERROR_SUCCESS;
}

DWORD WINAPI XInputGetCapabilitiesEx(DWORD unknown, DWORD index, DWORD flags, XINPUT_CAPABILITIES_EX *caps)
{
    struct gipb_pad snap;
    (void)unknown;
    (void)flags;
    if (!caps)
        return ERROR_BAD_ARGUMENTS;
    if (!live_pad(index, &snap))
        return ERROR_DEVICE_NOT_CONNECTED;
    ZeroMemory(caps, sizeof(*caps));
    fill_capabilities(&caps->Capabilities);
    caps->VendorId = snap.vendor_id;
    caps->ProductId = snap.product_id;
    return ERROR_SUCCESS;
}

DWORD WINAPI XInputGetBatteryInformation(DWORD index, BYTE type, XINPUT_BATTERY_INFORMATION *info)
{
    struct gipb_pad snap;
    if (!info)
        return ERROR_BAD_ARGUMENTS;
    if (!live_pad(index, &snap))
        return ERROR_DEVICE_NOT_CONNECTED;
    /* Only wired controllers are supported, and they have no headset */
    info->BatteryType = type == BATTERY_DEVTYPE_GAMEPAD ? BATTERY_TYPE_WIRED : BATTERY_TYPE_DISCONNECTED;
    info->BatteryLevel = type == BATTERY_DEVTYPE_GAMEPAD ? BATTERY_LEVEL_FULL : BATTERY_LEVEL_EMPTY;
    return ERROR_SUCCESS;
}

DWORD WINAPI XInputGetKeystroke(DWORD index, DWORD reserved, XINPUT_KEYSTROKE *keystroke)
{
    struct gipb_pad snap;
    (void)reserved;
    if (!keystroke)
        return ERROR_BAD_ARGUMENTS;
    if (index == XUSER_INDEX_ANY) {
        for (DWORD i = 0; i < GIPB_MAX_PADS; i++) {
            if (live_pad(i, &snap))
                return ERROR_EMPTY;
        }
        return ERROR_DEVICE_NOT_CONNECTED;
    }
    return live_pad(index, &snap) ? ERROR_EMPTY : ERROR_DEVICE_NOT_CONNECTED;
}

DWORD WINAPI XInputGetDSoundAudioDeviceGuids(DWORD index, GUID *render, GUID *capture)
{
    struct gipb_pad snap;
    if (render)
        ZeroMemory(render, sizeof(*render));
    if (capture)
        ZeroMemory(capture, sizeof(*capture));
    return live_pad(index, &snap) ? ERROR_SUCCESS : ERROR_DEVICE_NOT_CONNECTED;
}

DWORD WINAPI XInputGetAudioDeviceIds(DWORD index, LPWSTR render, UINT *render_count,
                                     LPWSTR capture, UINT *capture_count)
{
    struct gipb_pad snap;
    (void)render;
    (void)capture;
    if (render_count)
        *render_count = 0;
    if (capture_count)
        *capture_count = 0;
    return live_pad(index, &snap) ? ERROR_SUCCESS : ERROR_DEVICE_NOT_CONNECTED;
}

DWORD WINAPI XInputWaitForGuideButton(DWORD index, DWORD flags, void *unknown)
{
    (void)index;
    (void)flags;
    (void)unknown;
    return ERROR_NOT_SUPPORTED;
}

DWORD WINAPI XInputCancelGuideButtonWait(DWORD index)
{
    (void)index;
    return ERROR_SUCCESS;
}

DWORD WINAPI XInputPowerOffController(DWORD index)
{
    (void)index;
    return ERROR_SUCCESS;
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, void *reserved)
{
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH)
        DisableThreadLibraryCalls(instance);
    return TRUE;
}

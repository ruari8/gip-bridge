/*
 * Windows console tool: loads an XInput DLL the way a game would and prints
 * controller state, so the Wine side can be tested without a game.
 *
 *   wine xinput-test.exe [seconds] [dll name]
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <xinput.h>

typedef DWORD (WINAPI *get_state_fn)(DWORD, XINPUT_STATE *);
typedef DWORD (WINAPI *set_state_fn)(DWORD, XINPUT_VIBRATION *);

int main(int argc, char **argv)
{
    int seconds = argc > 1 ? atoi(argv[1]) : 10;
    const char *dll = argc > 2 ? argv[2] : "xinput1_4.dll";

    HMODULE mod = LoadLibraryA(dll);
    if (!mod) {
        printf("cannot load %s (error %lu)\n", dll, GetLastError());
        return 1;
    }
    char path[MAX_PATH];
    GetModuleFileNameA(mod, path, sizeof(path));
    printf("loaded %s\n", path);

    get_state_fn get_state = (get_state_fn)(void *)GetProcAddress(mod, (LPCSTR)100);
    if (!get_state)
        get_state = (get_state_fn)(void *)GetProcAddress(mod, "XInputGetState");
    set_state_fn set_state = (set_state_fn)(void *)GetProcAddress(mod, "XInputSetState");

    DWORD last_packet[XUSER_MAX_COUNT] = { 0 };
    BOOL was_connected[XUSER_MAX_COUNT] = { 0 };
    DWORD end = GetTickCount() + (DWORD)seconds * 1000;

    while ((LONG)(end - GetTickCount()) > 0) {
        for (DWORD i = 0; i < XUSER_MAX_COUNT; i++) {
            XINPUT_STATE st;
            BOOL connected = get_state(i, &st) == ERROR_SUCCESS;
            if (connected != was_connected[i]) {
                printf("pad %lu %s\n", i, connected ? "connected" : "disconnected");
                was_connected[i] = connected;
                if (connected && set_state) {
                    XINPUT_VIBRATION v = { 20000, 20000 };
                    set_state(i, &v);
                    Sleep(300);
                    v.wLeftMotorSpeed = v.wRightMotorSpeed = 0;
                    set_state(i, &v);
                }
            }
            if (connected && st.dwPacketNumber != last_packet[i]) {
                last_packet[i] = st.dwPacketNumber;
                XINPUT_GAMEPAD *g = &st.Gamepad;
                printf("pad %lu  buttons %04x  LT %3u RT %3u  L (%6d,%6d)  R (%6d,%6d)\n",
                       i, g->wButtons, g->bLeftTrigger, g->bRightTrigger,
                       g->sThumbLX, g->sThumbLY, g->sThumbRX, g->sThumbRY);
                fflush(stdout);
            }
        }
        Sleep(16);
    }
    return 0;
}

// SbcTest: a hands-on check of XAPI's Steel Battalion controller support
// (XDEVICE_TYPE_STEEL_BATTALION, XID type 0x80). Plug the controller into any
// port and run this. It prints which ports XAPI sees it on, then one line per
// new report: buttons, levers, pedals, tuner dial and gear. Each button's light
// follows its button and the gear lights follow the lever; at start-up (and
// whenever Start is held for 2 s) every light sweeps from off to full and back.
//
// Output goes through OutputDebugStringA, so it shows on xbWatson, any XBDM
// notification listener, or xemu's serial port; the screen stays black.
#include <xtl.h>
#include <stdarg.h>
#include <stdio.h>

static void Print(const char *fmt, ...)
{
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    OutputDebugStringA(buf);
}

static const char *GearName(CHAR gear)
{
    static const char *names[] = {"R", "N", "between", "1", "2", "3", "4", "5"};
    return (gear >= XINPUT_SB_GEAR_R && gear <= XINPUT_SB_GEAR_5) ? names[gear + 2] : "?";
}

// Lights that mirror the controls: buttons 3..32 own lights 4..33; one gear light.
static void LightsFromState(const XINPUT_STEEL_BATTALION *sb, XINPUT_STEEL_BATTALION_LIGHTS *lights)
{
    ZeroMemory(lights, sizeof(*lights));
    for (int button = XINPUT_SB_BUTTON_EJECT; button <= XINPUT_SB_BUTTON_COMM5; ++button) {
        if (XINPUT_SB_BUTTON_DOWN(sb, button)) {
            XINPUT_SB_SET_LIGHT(lights, button + 1, 15);
        }
    }
    if (sb->cGearLever == XINPUT_SB_GEAR_R) {
        XINPUT_SB_SET_LIGHT(lights, XINPUT_SB_LIGHT_GEAR_R, 15);
    } else if (sb->cGearLever == XINPUT_SB_GEAR_N) {
        XINPUT_SB_SET_LIGHT(lights, XINPUT_SB_LIGHT_GEAR_N, 15);
    } else if (sb->cGearLever >= XINPUT_SB_GEAR_1 && sb->cGearLever <= XINPUT_SB_GEAR_5) {
        XINPUT_SB_SET_LIGHT(lights, XINPUT_SB_LIGHT_GEAR_1 + sb->cGearLever - 1, 15);
    }
}

typedef struct {
    HANDLE handle;
    DWORD packet;
    XINPUT_FEEDBACK feedback;     // must stay put while an XInputSetState is pending
    BOOL pending;
    XINPUT_STEEL_BATTALION_LIGHTS sent;
    int sweepStep;                // >= 0 while the light test runs
    int startHeldTicks;
} SbcPort;

// Send the lights if they changed and the last packet has finished.
static void SendLights(int port, SbcPort *p, const XINPUT_STEEL_BATTALION_LIGHTS *want)
{
    if (p->pending) {
        if (p->feedback.Header.dwStatus == ERROR_IO_PENDING) {
            return;
        }
        p->pending = FALSE;
        if (p->feedback.Header.dwStatus != ERROR_SUCCESS) {
            Print("SbcTest: port %d lights failed, status %lu\n", port + 1, p->feedback.Header.dwStatus);
        }
    }
    if (!memcmp(want, &p->sent, sizeof(*want))) {
        return;
    }
    ZeroMemory(&p->feedback, sizeof(p->feedback));
    p->feedback.SteelBattalionLights = *want;
    p->sent = *want;
    DWORD result = XInputSetState(p->handle, &p->feedback);
    if (result == ERROR_IO_PENDING) {
        p->pending = TRUE;
    } else if (result != ERROR_SUCCESS) {
        Print("SbcTest: port %d XInputSetState returned %lu\n", port + 1, result);
    }
}

int main(void)
{
    SbcPort ports[4];
    DWORD lastSbc = ~0u;
    ZeroMemory(ports, sizeof(ports));

    XDEVICE_PREALLOC_TYPE prealloc[] = {
        {XDEVICE_TYPE_GAMEPAD, 4},
        {XDEVICE_TYPE_STEEL_BATTALION, 4},
    };
    XInitDevices(sizeof(prealloc) / sizeof(prealloc[0]), prealloc);
    Print("SbcTest: ready - plug in a Steel Battalion controller (runs for 5 minutes)\n");

    for (int tick = 0; tick < 6000; ++tick) {     // 50 ms ticks
        DWORD sbc = XGetDevices(XDEVICE_TYPE_STEEL_BATTALION);
        if (sbc != lastSbc || tick % 100 == 0) {
            Print("SbcTest: ports steel battalion=0x%lx gamepads=0x%lx\n", sbc, XGetDevices(XDEVICE_TYPE_GAMEPAD));
            lastSbc = sbc;
        }

        for (int port = 0; port < 4; ++port) {
            SbcPort *p = &ports[port];
            if ((sbc & (1u << port)) && !p->handle) {
                ZeroMemory(p, sizeof(*p));
                p->handle = XInputOpen(XDEVICE_TYPE_STEEL_BATTALION, port, XDEVICE_NO_SLOT, NULL);
                Print("SbcTest: port %d controller %s\n", port + 1, p->handle ? "opened" : "failed to open");
                if (p->handle) {
                    XINPUT_CAPABILITIES caps;
                    DWORD r = XInputGetCapabilities(p->handle, &caps);
                    Print("SbcTest: port %d capabilities %lu, subtype 0x%02x\n", port + 1, r, caps.SubType);
                    for (int i = 0; i < 20; ++i) {
                        p->sent.bLights[i] = 0xFF;      // force the first send
                    }
                    p->sweepStep = 0;
                }
            } else if (!(sbc & (1u << port)) && p->handle) {
                XInputClose(p->handle);     // completes any pending light packet
                p->handle = NULL;
                Print("SbcTest: port %d controller removed\n", port + 1);
            }
            if (!p->handle) {
                continue;
            }

            XINPUT_STATE state;
            ZeroMemory(&state, sizeof(state));
            if (XInputGetState(p->handle, &state) != ERROR_SUCCESS) {
                continue;
            }
            const XINPUT_STEEL_BATTALION *sb = &state.SteelBattalion;
            if (state.dwPacketNumber != p->packet) {
                p->packet = state.dwPacketNumber;
                Print("SbcTest: port %d #%lu buttons=%04x%04x%04x aim=%u,%u rot=%d sight=%d,%d "
                      "pedals=%u,%u,%u tuner=%u gear=%s\n",
                      port + 1, state.dwPacketNumber, sb->wButtons[2], sb->wButtons[1], sb->wButtons[0],
                      sb->wAimingX, sb->wAimingY, sb->sRotationLever, sb->sSightChangeX, sb->sSightChangeY,
                      sb->wLeftPedal, sb->wMiddlePedal, sb->wRightPedal, sb->bTunerDial & 0x0F,
                      GearName(sb->cGearLever));
            }

            // Hold Start for 2 s: light test.
            p->startHeldTicks = XINPUT_SB_BUTTON_DOWN(sb, XINPUT_SB_BUTTON_START) ? p->startHeldTicks + 1 : 0;
            if (p->startHeldTicks == 40) {
                p->sweepStep = 0;
            }

            XINPUT_STEEL_BATTALION_LIGHTS want;
            if (p->sweepStep >= 0 && p->sweepStep < 32) {
                int level = p->sweepStep < 16 ? p->sweepStep : 31 - p->sweepStep;
                ZeroMemory(&want, sizeof(want));
                for (int n = XINPUT_SB_LIGHT_FIRST; n <= XINPUT_SB_LIGHT_LAST; ++n) {
                    XINPUT_SB_SET_LIGHT(&want, n, level);
                }
                if (++p->sweepStep == 32) {
                    p->sweepStep = -1;
                    Print("SbcTest: port %d light test done\n", port + 1);
                }
            } else {
                LightsFromState(sb, &want);
            }
            SendLights(port, p, &want);
        }
        Sleep(50);
    }

    Print("SbcTest: done\n");
    return 0;
}

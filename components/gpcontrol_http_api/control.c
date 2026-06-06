/* control.c — legacy gpControl "command" path builders. */
#include "gpcontrol_http_control.h"
#include "gpcontrol_http_internal.h"

int gpcontrol_http_control_shutter(char *buf, size_t n, bool start)
{
    return gpcontrol_http_emit(buf, n, "/gp/gpControl/command/shutter?p=%d",
                               start ? 1 : 0);
}

int gpcontrol_http_control_mode(char *buf, size_t n, int mode)
{
    if (mode < 0) {
        return -1;
    }
    return gpcontrol_http_emit(buf, n, "/gp/gpControl/command/mode?p=%d", mode);
}

int gpcontrol_http_control_sub_mode(char *buf, size_t n, int mode, int sub_mode)
{
    if (mode < 0 || sub_mode < 0) {
        return -1;
    }
    return gpcontrol_http_emit(buf, n,
                               "/gp/gpControl/command/sub_mode?mode=%d&sub_mode=%d",
                               mode, sub_mode);
}

int gpcontrol_http_control_sleep(char *buf, size_t n)
{
    return gpcontrol_http_emit(buf, n, "/gp/gpControl/command/system/sleep");
}

int gpcontrol_http_control_pair_complete(char *buf, size_t n, bool success,
                                         const char *device_name)
{
    if (!device_name) {
        return -1;
    }
    return gpcontrol_http_emit(
        buf, n,
        "/gp/gpControl/command/wireless/pair/complete?success=%d&deviceName=%s",
        success ? 1 : 0, device_name);
}

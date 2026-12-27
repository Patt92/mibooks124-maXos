/* Takes the place of com.apple.BlueTool on the Mi Book S. bluetoothd asks that service to boot the Bluetooth chip before it opens the line; Apple's
 * knows only Apple's chips. This one runs malum-bluetooth.pl and answers with what came of it. Messages, from bluetoothd of 27.3.1:
 * {kMsgId: "RunBuiltinScript", kMsgArgs: {script: "boot"}} -> {result: 0 or an error, manufacturer, firmware}. "init" powers the
 * chip, which here is part of "boot". Other requests are refused. */
#include <dispatch/dispatch.h>
#include <errno.h>
#include <spawn.h>
#include <string.h>
#include <sys/wait.h>
#include <syslog.h>
#include <xpc/xpc.h>

static const char kProgram[] = "/usr/local/malum/malum-bluetooth.pl";
enum { kNoFirmware = 13, kRefused = 10 }; /* numbers bluetoothd logs and gives up on */

static int boot_chip(void) {
    char *arguments[] = {(char *)kProgram, NULL}, *environment[] = {"PATH=/usr/bin:/bin", NULL};
    pid_t child;
    int status = 0;
    if (posix_spawn(&child, kProgram, NULL, NULL, arguments, environment) != 0) return kNoFirmware;
    while (waitpid(child, &status, 0) < 0) {
        if (errno != EINTR) return kNoFirmware;
    }
    return WIFEXITED(status) && WEXITSTATUS(status) == 0 ? 0 : kNoFirmware;
}

static void answer(xpc_connection_t peer, xpc_object_t message) {
    if (xpc_get_type(message) != XPC_TYPE_DICTIONARY) return;
    xpc_object_t reply = xpc_dictionary_create_reply(message);
    if (!reply) return;
    const char *id = xpc_dictionary_get_string(message, "kMsgId");
    xpc_object_t arguments = xpc_dictionary_get_dictionary(message, "kMsgArgs");
    const char *script = id && arguments && strcmp(id, "RunBuiltinScript") == 0 ? xpc_dictionary_get_string(arguments, "script") : NULL;
    const int result = !script ? kRefused : strcmp(script, "boot") == 0 ? boot_chip() : strcmp(script, "init") == 0 ? 0 : kRefused;
    syslog(LOG_NOTICE, "%s: result %d", script ? script : "other request", result);
    xpc_dictionary_set_int64(reply, "result", result);
    xpc_dictionary_set_int64(reply, "manufacturer", 0);
    xpc_dictionary_set_string(reply, "firmware", "WCN3998");
    xpc_connection_send_message(peer, reply);
    xpc_release(reply);
}

int main(void) {
    dispatch_queue_t queue = dispatch_queue_create("local.malum.bluetool", NULL); /* one request at a time */
    xpc_connection_t service = xpc_connection_create_mach_service("com.apple.BlueTool", queue, XPC_CONNECTION_MACH_SERVICE_LISTENER);
    openlog("malum-bluetool", LOG_PID, LOG_DAEMON);
    xpc_connection_set_event_handler(service, ^(xpc_object_t peer) {
      if (xpc_get_type(peer) != XPC_TYPE_CONNECTION) return;
      if (xpc_connection_get_euid(peer) != 0) {
          xpc_connection_cancel(peer);
          return;
      }
      xpc_connection_set_target_queue(peer, queue);
      xpc_connection_set_event_handler(peer, ^(xpc_object_t message) {
        answer(peer, message);
      });
      xpc_connection_resume(peer);
    });
    xpc_connection_resume(service);
    dispatch_main();
}

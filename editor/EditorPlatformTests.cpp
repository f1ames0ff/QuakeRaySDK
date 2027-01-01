// Copyright (c) 2026 f1ames0ff <f1am3sdev.github@protonmail.com>
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation; either version 2 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License along
// with this program; if not, write to the Free Software Foundation, Inc.,
// 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
//

#include "EditorPlatform.h"

#include <chrono>
#include <cstdio>
#include <string>
#include <thread>

namespace
{

bool Check(bool cond, const char *msg)
{
    if (!cond)
    {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        return false;
    }
    return true;
}

bool WaitForProcessExit(EditorChildProcess &proc, int timeoutMs, int &outExitCode)
{
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (std::chrono::steady_clock::now() < deadline)
    {
        if (!EditorIsProcessRunning(proc, &outExitCode))
        {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return false;
}

EditorProcessLaunch MakeShellLaunch(const char *command)
{
    EditorProcessLaunch launch;
#if defined(_WIN32)
    launch.executable = "C:\\Windows\\System32\\cmd.exe";
    launch.arguments = { "/c", command };
#else
    launch.executable = "/bin/sh";
    launch.arguments = { "-c", command };
#endif
    return launch;
}

bool TestDirectChildProcessLifecycle()
{
#if defined(_WIN32)
    const EditorProcessLaunch launch = MakeShellLaunch("exit 7");
#else
    const EditorProcessLaunch launch = MakeShellLaunch("sleep 0.08 && exit 7");
#endif

    EditorChildProcess proc;
    std::string error;
    if (!Check(EditorSpawnProcess(launch, proc, error),
               ("EditorSpawnProcess failed: " + error).c_str()))
    {
        return false;
    }
    if (!Check(proc.IsActive(), "spawned process should be active"))
    {
        EditorDetachProcess(proc);
        return false;
    }

#if !defined(_WIN32)
    int runningCode = 0;
    if (!Check(EditorIsProcessRunning(proc, &runningCode),
               "80ms child process should still be running immediately after spawn"))
    {
        return false;
    }
#endif

    int exitCode = 0;
    if (!Check(WaitForProcessExit(proc, 3000, exitCode), "direct child process did not exit in time"))
    {
        EditorDetachProcess(proc);
        return false;
    }

    return Check(!proc.IsActive(), "process handle should clear after exit") &&
           Check(exitCode == 7, "direct child exit code mismatch");
}

#if !defined(_WIN32)
bool TestWrapperGrandchildProcessGroupTracking()
{
    // Wrapper /bin/sh exits immediately after spawning background sleep in the same PGID.
    const EditorProcessLaunch launch = MakeShellLaunch("sleep 0.30 &");
    EditorChildProcess proc;
    std::string error;
    if (!Check(EditorSpawnProcess(launch, proc, error),
               ("wrapper EditorSpawnProcess failed: " + error).c_str()))
    {
        return false;
    }

    bool observedDirectExitedWhileGroupAlive = false;
    const auto directDeadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
    while (std::chrono::steady_clock::now() < directDeadline)
    {
        int code = 0;
        const bool running = EditorIsProcessRunning(proc, &code);
        if (!running)
        {
            break;
        }
        if (proc.directExited)
        {
            observedDirectExitedWhileGroupAlive = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    if (!Check(observedDirectExitedWhileGroupAlive,
               "process group did not stay active after wrapper process exited"))
    {
        EditorDetachProcess(proc);
        return false;
    }

    int exitCode = -1;
    if (!Check(WaitForProcessExit(proc, 3000, exitCode),
               "grandchild process in group did not finish in time"))
    {
        EditorDetachProcess(proc);
        return false;
    }

    return Check(!proc.IsActive(), "process group should clear once grandchild exits") &&
           Check(exitCode == 0, "wrapper exit code should be preserved");
}
#endif

bool TestDetachProcessClearsHandle()
{
#if defined(_WIN32)
    const EditorProcessLaunch launch = MakeShellLaunch("exit 0");
#else
    const EditorProcessLaunch launch = MakeShellLaunch("sleep 0.08");
#endif

    EditorChildProcess proc;
    std::string error;
    if (!Check(EditorSpawnProcess(launch, proc, error),
               ("detach test EditorSpawnProcess failed: " + error).c_str()))
    {
        return false;
    }

    const bool activeBefore = proc.IsActive();
    EditorDetachProcess(proc);
    const bool activeAfter = proc.IsActive();
    int code = 0;
    const bool runningAfter = EditorIsProcessRunning(proc, &code);

    std::this_thread::sleep_for(std::chrono::milliseconds(120));
    return Check(activeBefore && !activeAfter && !runningAfter,
                 "EditorDetachProcess did not clear process state");
}

} // namespace

int main()
{
    if (!TestDirectChildProcessLifecycle())
    {
        return 1;
    }
#if !defined(_WIN32)
    if (!TestWrapperGrandchildProcessGroupTracking())
    {
        return 1;
    }
#endif
    if (!TestDetachProcessClearsHandle())
    {
        return 1;
    }

    std::printf("All EditorPlatformTests passed.\n");
    return 0;
}

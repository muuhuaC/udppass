# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## Project Overview

SuperControl Plus is a Windows remote control application written in C++ using MFC (Microsoft Foundation Classes). It implements a client-server architecture for remote desktop management with features like file browsing, screen monitoring, mouse control, and screen locking.

**Note**: This is educational/reference code (远控plus代码 = "Remote Control Plus Code") from a course curriculum.

## Build Commands

This project uses Visual Studio 2022 with MSBuild:

```bash
# Build from command line (requires Visual Studio Developer Command Prompt)
msbuild SuperControl.sln /p:Configuration=Release /p:Platform=x64

# Build Debug
msbuild SuperControl.sln /p:Configuration=Debug /p:Platform=Win32
```

Open `SuperControl.sln` in Visual Studio 2022 for IDE-based development.

**Build Requirements:**
- Visual Studio 2022 with C++ workload
- Windows SDK 10.0+
- MFC libraries (included with VS C++ workload)
- Platform Toolset: v143

## Architecture

### Three-Tier Structure

```
SControlClient/     - GUI application (MFC dialogs)
SControlServer/     - Headless server component
SControlNetWork/    - UDP relay library for NAT traversal
```

### Communication Protocol

Binary packet-based protocol defined in `Common.h`:
- Header: `0xFEFF` (magic bytes)
- Length: DWORD
- Command: WORD (1-8)
- Data: Variable length
- Checksum: WORD (byte sum)

Default TCP port: 6888

### Command Codes (in `CmdProcessor.h`)

| Cmd | Function | Description |
|-----|----------|-------------|
| 1 | GetDriveInfo | List available drives |
| 2 | GetFileInfo | List directory contents |
| 3 | DownLoadFile | Download file (10KB chunks) |
| 4 | DelFile | Delete file |
| 5 | ScreenWatch | Capture screen (PNG via GDI+) |
| 6 | ControlMouse | Remote mouse control |
| 7 | LockMachine | Lock screen |
| 8 | UnLockMachine | Unlock screen |

### Key Implementation Files

- `SControlServer/IocpServer.h` - IOCP-based async I/O server
- `SControlServer/CmdProcessor.h` - Command dispatch and implementation
- `SControlServer/Common.h` - CPacket class and protocol structures
- `SControlClient/SControlClientDlg.h` - Main client UI
- `SControlNetWork/UDPPassNetWork.h` - NAT traversal logic

### Threading Model

- Server uses IOCP (I/O Completion Ports) for scalable async networking
- Thread pool with work queue for task dispatch
- MThread class provides thread management utilities

## Code Conventions

- **Class prefix**: `C` (CPacket, CIocpServer, CClientSocket)
- **Member variables**: `m_` prefix (m_clntSocket, m_buffer)
- **Pointers**: `p` prefix (pClient, pData)
- **Header guards**: `#pragma once` exclusively
- **Templates**: Used for overlapped operations (AcceptOverlapped<op>, RecvOverlapped<op>)

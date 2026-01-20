/**
 * @file UDPPassClient.h
 * @brief UDP穿透控制端(Client) - 运行在控制方的机器上
 *
 * ============================================================================
 *                           控制端在UDP穿透中的角色
 * ============================================================================
 *
 * 【什么是控制端】
 * 控制端是远程控制系统中发起控制的一方,通常带有GUI界面,用户可以:
 * - 查看在线的被控端列表
 * - 选择被控端建立连接
 * - 发送远程控制命令(文件管理、屏幕监控、鼠标控制等)
 *
 * 【控制端的网络挑战】
 * 控制端也可能位于NAT后面(如家庭网络),需要通过UDP穿透与被控端建立P2P连接。
 *
 * 【控制端工作流程】
 *
 *   控制端(用户)                  中继服务器                   被控端
 *        │                            │                          │
 *    (1) │── TCP连接 + 注册(101) ────►│                          │
 *        │   发送MUserInfo            │                          │
 *        │                            │                          │
 *    (2) │── UDP注册(101) ───────────►│                          │
 *        │   NAT记录映射              │                          │
 *        │                            │                          │
 *    (3) │◄── 在线列表(102) ──────────│                          │
 *        │   【GUI显示在线被控端】     │                          │
 *        │                            │                          │
 *    (4) │══ 用户选择要连接的被控端 ══│                          │
 *        │                            │                          │
 *    (5) │── 连接请求(104) ──────────►│                          │
 *        │   ConnectIds{自己,目标}    │                          │
 *        │                            │                          │
 *    (6) │◄── 被控端地址(105) ────────│── 控制端地址(105) ───────►│ (7)
 *        │                            │                          │
 *    (8) │◄═══════════════════════════════════════════════════════│ (9)
 *        │            双方互发UDP打洞包,建立P2P连接               │
 *        │                            │                          │
 *   (10) │══════════════ 发送远程控制命令(文件、截图、鼠标) ══════►│
 *        │                            │                          │
 *
 * 【与被控端的区别】
 * - 控制端: 主动发起连接请求(命令104),有GUI界面
 * - 被控端: 被动等待连接,运行在后台
 *
 * ============================================================================
 */

#pragma once
#include "framework.h"
#include "Common.h"
#include "MThread.h"
#include <string>
#include <vector>
#include <atomic>
#include <map>

/**
 * @class UDPPassClient
 * @brief UDP穿透控制端类 - 带GUI的远程控制客户端
 *
 * 【主要功能】
 * 1. 向中继服务器注册,获取在线被控端列表
 * 2. 选择被控端,请求建立P2P连接
 * 3. UDP打洞建立直连后,发送远程控制命令
 */
class UDPPassClient : public CMFuncBase
{
private:
	/**
	 * @brief 当前用户(自己)的信息
	 *
	 * 包含:
	 * - id: 唯一标识(用GetTickCount64生成)
	 * - ip/port: 初始为空,由服务器通过102命令告知公网地址
	 */
	MUserInfo						m_currentUser;

	/**
	 * @brief 其他在线用户(被控端)映射表 <用户ID, 用户信息>
	 *
	 * 从中继服务器收到的在线用户列表(命令102)
	 * GUI从这里读取数据显示被控端列表
	 *
	 * @note 不包含自己,只包含其他在线用户
	 */
	std::map<long long, MUserInfo>	m_mapAddrs;

	/**
	 * @brief 中继服务器的UDP地址
	 */
	sockaddr_in						m_udpAddr;

	/**
	 * @brief 中继服务器的TCP地址
	 */
	sockaddr_in						m_tcpAddr;

	/**
	 * @brief UDP套接字 - 用于NAT穿透
	 */
	SOCKET							m_udpSock;

	/**
	 * @brief TCP套接字 - 与中继服务器的TCP连接
	 */
	SOCKET							m_tcpSock;

	/**
	 * @brief 线程池
	 */
	CMThreadPool					m_thpool;

	/**
	 * @brief 停止标志(原子变量,线程安全)
	 */
	std::atomic<bool>				m_stop;

	/**
	 * @brief GUI窗口句柄
	 * @note 用于向GUI发送消息(如刷新在线列表)
	 */
	HWND							m_hWnd;

	/**
	 * @brief 待处理的P2P连接数据包
	 *
	 * 当收到命令105(对方地址)时,保存到此变量
	 * ThreadUDPPass线程读取此包进行打洞
	 */
	CPacket							m_udpConectPack;

private:
	/**
	 * @brief TCP通信线程 - 与中继服务器保持TCP连接
	 *
	 * 【功能】
	 * 1. 连接到中继服务器
	 * 2. 发送注册包(命令101)
	 * 3. 循环接收服务器消息(在线列表、连接响应等)
	 *
	 * @return -1 线程退出
	 */
	int ThreadTcpProc();

	/**
	 * @brief UDP通信线程 - 处理UDP消息
	 *
	 * 【功能】
	 * 1. 向服务器发送UDP注册包,让NAT记录映射
	 * 2. 等待服务器确认
	 * 3. 循环接收UDP消息(P2P数据)
	 *
	 * @return -1 线程退出
	 */
	int ThreadUdpProc();

	/**
	 * @brief UDP打洞线程 - 向被控端发送打洞包
	 *
	 * 【触发时机】
	 * 收到命令105(对方地址)后启动
	 *
	 * 【功能】
	 * 连续发送多个UDP包(ping)到被控端的公网地址
	 * 这些包会"打洞",让NAT允许来自被控端的数据包通过
	 *
	 * @return -1 线程退出
	 */
	int ThreadUDPPass();

	/**
	 * @brief 初始化网络环境(Windows特有)
	 *
	 * 调用WSAStartup初始化Winsock库
	 * Windows下使用socket前必须调用
	 */
	void InitSockEnv()
	{
		WSADATA wsaData;
		int ret = WSAStartup(MAKEWORD(1, 1), &wsaData);
		if (ret != 0)
		{
			TRACE("初始化网络库失败(错误码:%d 描述:%s)\r\n", ret, GetErrInfo(ret));
			AfxMessageBox(L"初始化网络库失败");
			exit(-1);
		}
	}

	/**
	 * @brief 释放网络环境(Windows特有)
	 *
	 * 调用WSACleanup清理Winsock库
	 */
	void DesSockEnv()
	{
		WSACleanup();
	}

	/**
	 * @brief 心跳保活线程
	 *
	 * 每1秒向服务器发送心跳包(命令103)
	 * 维持NAT映射和在线状态
	 *
	 * @return -1 线程退出
	 */
	int KeepOnline();

public:
	/**
	 * @brief 构造函数
	 *
	 * @param ip      中继服务器IP地址
	 * @param tcpPort 中继服务器TCP端口
	 * @param udpPort 中继服务器UDP端口
	 *
	 * @example
	 * @code
	 *     // 连接到公网中继服务器
	 *     UDPPassClient client("203.0.113.100", 8888, 8889);
	 *     client.Invoke(hWnd);
	 * @endcode
	 */
	UDPPassClient(const std::string& ip, short tcpPort, short udpPort);

	/**
	 * @brief 析构函数 - 释放网络资源
	 */
	~UDPPassClient();

	/**
	 * @brief 启动控制端
	 *
	 * @param hWnd GUI窗口句柄,用于接收消息通知
	 *
	 * 【启动流程】
	 * 1. 创建TCP套接字
	 * 2. 创建UDP套接字并绑定本地端口
	 * 3. 启动UDP和TCP通信线程
	 * 4. 启动线程池
	 *
	 * @return 1 成功, 0 失败
	 */
	int Invoke(HWND hWnd);

	/**
	 * @brief 处理UDP数据包
	 *
	 * @param pack 接收到的数据包
	 * @param addr 发送方地址
	 *
	 * 【处理的命令】
	 * P2P连接建立后,通过此函数处理被控端返回的响应数据
	 */
	void DealUdp(CPacket& pack, sockaddr_in& addr);

	/**
	 * @brief 处理TCP数据包
	 *
	 * @param pack 接收到的数据包
	 *
	 * 【处理的命令】
	 * - 102: 收到在线用户列表,更新GUI显示
	 * - 105: 收到被控端的公网地址,准备打洞
	 */
	void DealTcp(CPacket& pack);

	/**
	 * @brief 获取在线用户列表(供GUI使用)
	 *
	 * @return 在线用户映射表的引用
	 *
	 * @note GUI通过此方法获取数据显示被控端列表
	 */
	std::map<long long, MUserInfo>& GetMapAddrs();

	/**
	 * @brief 请求连接指定的被控端
	 *
	 * @param id 目标被控端的ID
	 *
	 * 【工作流程】
	 * 1. 构造ConnectIds结构{自己的ID, 目标ID}
	 * 2. 发送命令104到中继服务器
	 * 3. 服务器会将双方地址互相告知
	 * 4. 收到对方地址后自动开始打洞
	 *
	 * @example
	 * @code
	 *     // 用户在GUI中选择了一个被控端
	 *     long long targetId = selectedUser.id;
	 *     client.RequestConnect(targetId);
	 * @endcode
	 */
	void RequestConnect(long long id);

	/**
	 * @brief 向被控端发送测试消息
	 *
	 * P2P连接建立后,发送"hello"消息测试连通性
	 */
	void SentToBeCtrl();
};

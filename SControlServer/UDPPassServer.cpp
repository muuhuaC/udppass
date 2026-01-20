/**
 * @file UDPPassServer.cpp
 * @brief UDP穿透被控端实现
 *
 * 本文件实现了被控端的核心逻辑,包括:
 * - 向中继服务器注册(TCP + UDP双通道)
 * - 心跳保活维持NAT映射
 * - 接收并处理P2P连接请求
 * - UDP打洞建立与控制端的直连
 */

#include "pch.h"
#include "Common.h"
#include "UDPPassServer.h"
#include "CmdProcessor.h"

/**
 * @brief 外部命令处理器实例
 * @note 用于处理远程控制命令(文件操作、截图、鼠标等)
 */
extern CCmdProcessor cmdProc;

/**
 * @brief TCP通信线程 - 与中继服务器保持TCP连接
 *
 * 【工作流程】
 * 1. 连接到中继服务器的TCP端口
 * 2. 发送注册包,让服务器知道自己上线
 * 3. 循环接收服务器发来的消息
 *
 * @return -1 线程退出
 */
int UDPPassServer::ThreadTcpProc()
{
	// 步骤1: 连接到中继服务器(TCP)
	int ret = connect(m_tcpSock, (sockaddr*)&m_tcpAddr, sizeof(sockaddr_in));
	if (ret == -1)
	{
		printf("%s(%d):%s socket error tcp (%d) %s\n", __FILE__, __LINE__, __FUNCTION__, GetLastError(), strerror(errno));
		return -1;
	}

	// 步骤2: 发送注册包(命令101)
	// 告诉服务器自己的ID,服务器会记录并返回在线列表
	CPacket pack(101, (BYTE*)&m_currentUser, sizeof(MUserInfo));
	send(m_tcpSock, (char*)pack.Data(), pack.Size(), 0);

	// 步骤3: 循环接收服务器消息
	while (true)
	{
		char buf[1024]{};

		// 接收数据
		int ret = recv(m_tcpSock, buf, 1024, 0);
		if (ret <= 0)
		{
			// 连接断开
			closesocket(m_tcpSock);
			break;
		}

		// 解析数据包
		DWORD len = (int)ret;
		CPacket pack = CPacket((BYTE*)buf, len);
		if (len <= 0)
		{
			printf("%s(%d):%s packet parse error (%d) %s\n", __FILE__, __LINE__, __FUNCTION__, errno, strerror(errno));
			continue;
		}

		// 处理TCP数据包
		DealTcp(pack);
	}

	return -1;
}

/**
 * @brief UDP通信线程 - 处理UDP消息
 *
 * 【工作流程】
 * 1. 向服务器发送UDP注册包
 *    - 这一步非常关键!发送UDP包时,NAT会记录映射
 *    - 服务器收到后,可以从包的源地址获取我们的公网IP:端口
 * 2. 等待服务器确认响应
 * 3. 循环接收UDP消息
 *
 * @return -1 线程退出
 */
int UDPPassServer::ThreadUdpProc()
{
	// 步骤1: 发送UDP注册包(命令101)
	// 【关键】这个包经过NAT时,NAT会记录"内网地址:端口 <-> 公网地址:端口"的映射
	// 服务器收到这个包后,从源地址获取我们的公网地址
	CPacket pack(101, (BYTE*)&m_currentUser.id, sizeof(m_currentUser.id));
	sendto(m_udpSock, (char*)pack.Data(), pack.Size(),
		0, reinterpret_cast<sockaddr*>(&m_udpAddr), sizeof(sockaddr_in));

	// 步骤2: 等待服务器确认
	// 服务器收到注册包后会回复确认,这个响应包验证了NAT映射是有效的
	char buf[1024]{};
	sockaddr_in serv_addr{};
	int serv_addr_len = sizeof(serv_addr);
	recvfrom(m_udpSock, buf, sizeof(buf), 0, (sockaddr*)&serv_addr, &serv_addr_len);

	// 步骤3: 循环接收UDP消息
	// 可能收到:
	// - 来自控制端的远程控制命令(P2P连接建立后)
	// - 来自控制端的打洞包(命令123)
	while (true)
	{
		char buf[1024]{};
		sockaddr_in addr{};
		int addr_len{ sizeof(addr) };

		// 接收UDP数据
		int ret = recvfrom(m_udpSock, buf, 1024, 0, reinterpret_cast<sockaddr*>(&addr), &addr_len);

		// 解析数据包
		DWORD len = (int)ret;
		CPacket pack = CPacket(reinterpret_cast<byte*>(buf), len);
		if (len <= 0)
		{
			printf("%s(%d):%s packet parse error (%d) %s\n", __FILE__, __LINE__, __FUNCTION__, errno, strerror(errno));
			continue;
		}

		// 处理UDP数据包
		DealUdp(pack, addr);
	}
	return -1;
}

/**
 * @brief 心跳保活线程
 *
 * 【为什么需要心跳】
 *
 * 1. NAT映射会过期
 *    NAT路由器会记录内网设备的出站连接,但这个记录有过期时间(通常30秒-2分钟)。
 *    如果长时间不发包,NAT映射会被删除,导致外部无法再通过这个映射访问内网设备。
 *
 *    ┌────────────┐     ┌────────────┐     ┌────────────┐
 *    │   内网设备  │────►│    NAT     │────►│   服务器   │
 *    │ 192.168.1.x│     │映射表      │     │           │
 *    └────────────┘     │有过期时间   │     └────────────┘
 *                       └────────────┘
 *
 * 2. 服务器需要知道客户端是否在线
 *    如果客户端意外断开(断网、崩溃),服务器无法立即知道。
 *    通过心跳超时检测,服务器可以及时清理离线用户。
 *
 * @return -1 线程退出
 */
int UDPPassServer::KeepOnline()
{
	CPacket pack(103);  // 心跳包,命令103

	while (true)
	{
		// 每1秒发送一次心跳
		sendto(m_udpSock, (char*)pack.Data(), pack.Size(),
			0, reinterpret_cast<sockaddr*>(&m_udpAddr), sizeof(sockaddr_in));
		Sleep(1000);
	}
	return -1;
}

/**
 * @brief UDP打洞线程 - 向控制端发送打洞包
 *
 * 【UDP打洞原理详解】
 *
 * 假设被控端的NAT映射为:
 *   内网 192.168.1.100:23456 <--NAT--> 公网 203.0.113.50:54321
 *
 * 控制端的NAT映射为:
 *   内网 10.0.0.100:12345 <--NAT--> 公网 198.51.100.80:43210
 *
 * 打洞过程:
 *
 *   被控端                    各自的NAT                    控制端
 *      │                                                    │
 *      │                   被控端NAT                        │
 *      │──UDP(ping)───────►│                               │
 *      │   目标:198.51...  │  记录:允许来自                │
 *      │                   │  198.51.100.80的响应          │
 *      │                   │──(包被控制端NAT丢弃)───────────│
 *      │                   │                     控制端NAT │
 *      │                   │                               │◄──UDP(ping)──│
 *      │                   │         记录:允许来自        │  目标:203.0...
 *      │                   │         203.0.113.50的响应    │
 *      │◄──────────────────│──(包被被控端NAT放行!)─────────│
 *      │   因为之前发过包    │                               │
 *      │   NAT认为是响应    │                               │
 *      │                   │                               │
 *      │◄═════════════════════════════════════════════════►│
 *      │                 P2P连接建立成功!                   │
 *
 * @return -1 线程退出
 */
int UDPPassServer::ThreadUDPPass()
{
	// 构造打洞包(命令123,内容为"ping")
	CPacket pack(123, (BYTE*)"ping", 4);

	// 从m_udpConectPack中获取控制端的公网地址
	MUserInfo* pMInfo = (MUserInfo*)m_udpConectPack.sData.c_str();

	// 构造控制端的地址结构
	sockaddr_in addr{};
	addr.sin_family = AF_INET;
	addr.sin_addr.s_addr = inet_addr(pMInfo->ip);   // 控制端的公网IP
	addr.sin_port = htons(pMInfo->port);            // 控制端的公网端口

	// 连续发送3个打洞包
	// 多发几个是为了提高成功率,因为UDP不保证送达
	for (int i = 0; i < 3; i++)
	{
		sendto(m_udpSock, (char*)pack.Data(), pack.Size(), 0, (sockaddr*)&addr, sizeof(sockaddr_in));
	}

	return -1;
}

/**
 * @brief 构造函数 - 初始化网络地址
 *
 * @param ip      中继服务器IP地址
 * @param tcpPort 中继服务器TCP端口
 * @param udpPort 中继服务器UDP端口
 */
UDPPassServer::UDPPassServer(const std::string& ip, short tcpPort, short udpPort)
	: m_tcpAddr()
	, m_udpAddr()
	, m_tcpSock(-1)
	, m_udpSock(-1)
	, m_thpool(5)        // 创建5个工作线程
	, m_currentUser("", 0)  // 初始化用户信息(IP和端口由服务器告知)
{
	// 配置TCP地址(中继服务器)
	memset(&m_tcpAddr, 0, sizeof(m_tcpAddr));
	m_tcpAddr.sin_family = AF_INET;
	m_tcpAddr.sin_addr.s_addr = inet_addr(ip.c_str());
	m_tcpAddr.sin_port = htons(tcpPort);

	// 配置UDP地址(中继服务器)
	memset(&m_udpAddr, 0, sizeof(m_udpAddr));
	m_udpAddr.sin_family = AF_INET;
	m_udpAddr.sin_addr.s_addr = inet_addr(ip.c_str());
	m_udpAddr.sin_port = htons(udpPort);
}

/**
 * @brief 析构函数 - 关闭套接字
 */
UDPPassServer::~UDPPassServer()
{
	closesocket(m_tcpSock);
	closesocket(m_udpSock);
}

/**
 * @brief 启动被控端
 *
 * 【启动流程】
 * 1. 创建TCP套接字(用于与服务器的可靠通信)
 * 2. 创建UDP套接字(用于NAT穿透)
 * 3. 绑定UDP本地端口(重要!固定端口便于NAT映射)
 * 4. 启动UDP和TCP通信线程
 * 5. 启动线程池
 *
 * @return 1 成功, 0 失败
 */
int UDPPassServer::Invoke()
{
	// 创建TCP套接字
	m_tcpSock = socket(AF_INET, SOCK_STREAM, 0);
	if (m_tcpSock == -1)
	{
		printf("%s(%d):%s socket error (%d) %s\n", __FILE__, __LINE__, __FUNCTION__, errno, strerror(errno));
		return 0;
	}

	// 创建UDP套接字
	m_udpSock = socket(AF_INET, SOCK_DGRAM, 0);
	if (m_udpSock == -1)
	{
		printf("%s(%d):%s socket error (%d) %s\n", __FILE__, __LINE__, __FUNCTION__, errno, strerror(errno));
		return 0;
	}

	// 绑定UDP本地端口
	// 【重要】固定本地端口,这样NAT映射更稳定
	// 不同的本地端口可能导致NAT映射不同的公网端口
	sockaddr_in localAddr{};
	localAddr.sin_family = AF_INET;
	localAddr.sin_addr.s_addr = 0;          // 绑定所有网卡
	localAddr.sin_port = 23456;             // [=======PORT======] 固定本地端口
	if (bind(m_udpSock, (sockaddr*)&localAddr, sizeof(sockaddr_in)) == -1)
	{
		printf("%s(%d):%s socket error udp (%d) %s\n", __FILE__, __LINE__, __FUNCTION__, errno, strerror(errno));
		return 0;
	}

	// 启动通信线程
	m_thpool.DispatchWork(CMWork(this, (MT_FUNC)&UDPPassServer::ThreadUdpProc));
	m_thpool.DispatchWork(CMWork(this, (MT_FUNC)&UDPPassServer::ThreadTcpProc));
	m_thpool.Invoke();

	return 1;
}

/**
 * @brief 处理UDP数据包 - 处理远程控制命令
 *
 * @param pack 接收到的数据包
 * @param addr 发送方地址(控制端的地址)
 *
 * 当P2P连接建立后,控制端会通过UDP发送远程控制命令。
 * 这些命令包括:
 * - 获取磁盘列表(命令1)
 * - 获取文件列表(命令2)
 * - 下载文件(命令3)
 * - 删除文件(命令4)
 * - 屏幕截图(命令5)
 * - 鼠标控制(命令6)
 * 等
 */
void UDPPassServer::DealUdp(CPacket& pack, sockaddr_in& addr)
{
	// 将命令分发给命令处理器
	std::list<CPacket> lstSends;
	cmdProc.DispatchCommand(pack, lstSends);

	// 发送处理结果给控制端
	while (lstSends.size() > 0)
	{
		// 调试输出(文件信息)
		PFILEINFO pFileInfo = (PFILEINFO)lstSends.front().sData.c_str();
		TRACE("* %s\r\n", pFileInfo->data.name);

		// 通过UDP发送响应
		sendto(m_udpSock, (char*)lstSends.front().Data(), lstSends.front().Size(), 0, (sockaddr*)&addr, sizeof(sockaddr_in));
		lstSends.pop_front();

		// 短暂延迟,避免发送过快导致丢包
		Sleep(10);
	}
}

/**
 * @brief 处理TCP数据包 - 处理服务器发来的控制消息
 *
 * @param pack 接收到的数据包
 *
 * 【处理的命令】
 * - 102: 在线用户列表
 * - 105: 控制端的公网地址(准备打洞)
 */
void UDPPassServer::DealTcp(CPacket& pack)
{
	switch (pack.nCmd)
	{
		/**
		 * 【命令102】收到在线用户列表
		 *
		 * 服务器会在以下情况发送此命令:
		 * - 新用户上线
		 * - 有用户离线
		 * - 用户地址更新
		 *
		 * 数据格式:
		 * sData = [MUserInfo_自己] [MUserInfo_用户2] [MUserInfo_用户3] ...
		 *
		 * 第一个是自己的信息,包含公网地址。
		 * 这样被控端就知道自己的公网地址了(虽然可能用不上)。
		 */
		case 102:
		{
			if (pack.sData.size() == 0)
			{
				break;  // 空列表(只有自己在线)
			}

			// 解析用户列表
			m_vecSockAddrs.resize(pack.sData.size() / sizeof(MUserInfo));
			memcpy(m_vecSockAddrs.data(), pack.sData.c_str(), pack.sData.size());

			// 第一个是自己的信息
			MUserInfo& mInfo = m_vecSockAddrs.at(0);

			// 转换IP为宽字符(用于显示)
			WCHAR wideIp[32]{};
			MultiByteToWideChar(CP_ACP, 0, mInfo.ip, 16, wideIp, 32);

			// 此时 m_vecSockAddrs[0] 是自己的信息(包含公网地址)
			// m_vecSockAddrs[1...n] 是其他在线用户
			break;
		}

		/**
		 * 【命令105】收到控制端的公网地址 - 准备打洞
		 *
		 * 当控制端请求连接被控端时,服务器会:
		 * 1. 把控制端的公网地址发给被控端(这个命令)
		 * 2. 把被控端的公网地址发给控制端
		 *
		 * 收到后,被控端需要:
		 * 1. 保存控制端的地址
		 * 2. 启动打洞线程,向控制端发送UDP包
		 */
		case 105:
		{
			// 保存控制端的地址信息
			m_udpConectPack = pack;

			// 启动打洞线程
			m_thpool.DispatchWork(CMWork(this, (MT_FUNC)&UDPPassServer::ThreadUDPPass));
			break;
		}
	}
}

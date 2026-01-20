/**
 * @file UDPPassClient.cpp
 * @brief UDP穿透控制端实现
 *
 * 本文件实现了控制端的核心逻辑,包括:
 * - 向中继服务器注册(TCP + UDP双通道)
 * - 接收并显示在线被控端列表
 * - 发起P2P连接请求
 * - UDP打洞建立与被控端的直连
 * - 发送远程控制命令
 */

#include "pch.h"
#include "UDPPassClient.h"

/**
 * @brief TCP通信线程 - 与中继服务器保持TCP连接
 *
 * 【工作流程】
 * 1. 连接到中继服务器的TCP端口
 * 2. 发送注册包,让服务器知道自己上线
 * 3. 循环接收服务器发来的消息(在线列表、连接响应等)
 *
 * @return -1 线程退出
 */
int UDPPassClient::ThreadTcpProc()
{
	// 步骤1: 连接到中继服务器(TCP)
	int ret = connect(m_tcpSock, (sockaddr*)&m_tcpAddr, sizeof(sockaddr_in));
	if (m_tcpSock == -1)
	{
		printf("%s(%d):%s socket error tcp (%d) %s\n", __FILE__, __LINE__, __FUNCTION__, errno, strerror(errno));
		return -1;
	}

	// 步骤2: 发送注册包(命令101)
	// 告诉服务器自己的ID和信息,服务器会记录并返回在线列表
	CPacket pack(101, (BYTE*)&m_currentUser, sizeof(MUserInfo));
	send(m_tcpSock, (char*)pack.Data(), pack.Size(), 0);

	// 步骤3: 循环接收服务器消息
	while (!m_stop)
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
		int len = (int)ret;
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
 * 1. 向服务器发送UDP注册包,让NAT记录映射
 * 2. 等待服务器确认响应
 * 3. 循环接收UDP消息(P2P数据)
 *
 * @return -1 线程退出
 */
int UDPPassClient::ThreadUdpProc()
{
	// 步骤1: 发送UDP注册包(命令101)
	// 【关键】这个包经过NAT时,NAT会记录映射
	// 服务器收到后,从源地址获取我们的公网地址
	CPacket pack(101, (BYTE*)&m_currentUser.id, sizeof(m_currentUser.id));
	sendto(m_udpSock, (char*)pack.Data(), pack.Size(),
		0, reinterpret_cast<sockaddr*>(&m_udpAddr), sizeof(sockaddr_in));

	// 步骤2: 等待服务器确认
	char buf[1024]{};
	sockaddr_in serv_addr{};
	int serv_addr_len = sizeof(serv_addr);
	recvfrom(m_udpSock, buf, sizeof(buf), 0, (sockaddr*)&serv_addr, &serv_addr_len);

	// 步骤3: 循环接收UDP消息
	while (!m_stop)
	{
		char buf[1024]{};
		sockaddr_in addr{};
		int addr_len{ sizeof(addr) };

		// 接收UDP数据
		int ret = recvfrom(m_udpSock, buf, 1024, 0, reinterpret_cast<sockaddr*>(&addr), &addr_len);

		// 解析数据包
		int len = (int)ret;
		CPacket pack = CPacket((BYTE*)buf, len);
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
 * @brief UDP打洞线程 - 向被控端发送打洞包
 *
 * 【工作原理】
 * 收到被控端的公网地址后,连续发送多个UDP包进行"打洞"。
 * 这些包会让控制端的NAT记录一条规则:允许来自被控端公网地址的数据包。
 *
 * 同时,被控端也在向控制端发送打洞包。
 * 当双方的NAT都记录了允许对方的规则后,P2P连接就建立成功了。
 *
 * @return -1 线程退出
 */
int UDPPassClient::ThreadUDPPass()
{
	// 构造打洞包(命令123,内容为"ping")
	CPacket pack(123, (BYTE*)"ping", 4);

	// 从m_udpConectPack中获取被控端的公网地址
	MUserInfo* pMInfo = (MUserInfo*)m_udpConectPack.sData.c_str();

	// 构造被控端的地址结构
	sockaddr_in addr{};
	addr.sin_family = AF_INET;
	addr.sin_addr.s_addr = inet_addr(pMInfo->ip);   // 被控端的公网IP
	addr.sin_port = htons(pMInfo->port);            // 被控端的公网端口

	// 连续发送10个打洞包
	// 比被控端多发几个,提高成功率
	for (int i = 0; i < 10; i++)
	{
		sendto(m_udpSock, (char*)pack.Data(), pack.Size(), 0, (sockaddr*)&addr, sizeof(sockaddr_in));
	}

	return -1;
}

/**
 * @brief 心跳保活线程
 *
 * 每1秒向服务器发送心跳包,维持NAT映射和在线状态
 *
 * @return -1 线程退出
 */
int UDPPassClient::KeepOnline()
{
	CPacket pack(103);  // 心跳包,命令103

	while (true)
	{
		sendto(m_udpSock, (char*)pack.Data(), pack.Size(),
			0, reinterpret_cast<sockaddr*>(&m_udpAddr), sizeof(sockaddr_in));
		Sleep(1000);
	}
	return -1;
}

/**
 * @brief 向被控端发送测试消息
 *
 * P2P连接建立后,可以调用此方法测试连通性。
 * 发送一个简单的"hello"消息到被控端。
 */
void UDPPassClient::SentToBeCtrl()
{
	// 检查是否有待连接的目标
	if (m_udpConectPack.nCmd != -1)
	{
		// 获取被控端地址
		MUserInfo* pMInfo = (MUserInfo*)m_udpConectPack.sData.c_str();
		sockaddr_in addr{};
		addr.sin_family = AF_INET;
		addr.sin_addr.s_addr = inet_addr(pMInfo->ip);
		addr.sin_port = htons(pMInfo->port);

		// 发送测试消息(命令2,文件列表请求)
		char multiPath[]{ "hello" };
		CPacket pack(2, (BYTE*)multiPath, strlen(multiPath));
		sendto(m_udpSock, (char*)pack.Data(), pack.Size(), 0, (sockaddr*)&addr, sizeof(sockaddr_in));
	}
}

/**
 * @brief 构造函数 - 初始化网络环境和地址
 *
 * @param ip      中继服务器IP地址
 * @param tcpPort 中继服务器TCP端口
 * @param udpPort 中继服务器UDP端口
 */
UDPPassClient::UDPPassClient(const std::string& ip, short tcpPort, short udpPort)
	: m_tcpAddr()
	, m_udpAddr()
	, m_tcpSock(-1)
	, m_udpSock(-1)
	, m_thpool(5)          // 创建5个工作线程
	, m_currentUser("", 0)    // 初始化用户信息
{
	// 初始化Windows网络库
	InitSockEnv();

	m_stop = false;

	// 配置TCP地址(中继服务器)
	memset(&m_udpAddr, 0, sizeof(m_tcpAddr));  // 注意:这里原代码有个小问题,清空的是m_udpAddr
	m_tcpAddr.sin_family = AF_INET;
	m_tcpAddr.sin_addr.s_addr = inet_addr(ip.c_str());
	m_tcpAddr.sin_port = htons(tcpPort);

	// 配置UDP地址(中继服务器)
	memset(&m_udpAddr, 0, sizeof(m_udpAddr));
	m_udpAddr.sin_family = AF_INET;
	m_udpAddr.sin_addr.s_addr = inet_addr(ip.c_str());
	m_udpAddr.sin_port = htons(udpPort);

	// 保存服务器IP到用户信息中
	memcpy(m_currentUser.ip, ip.c_str(), ip.size());
}

/**
 * @brief 析构函数 - 释放网络资源
 */
UDPPassClient::~UDPPassClient()
{
	m_stop = true;
	DesSockEnv();  // 清理Windows网络库
}

/**
 * @brief 启动控制端
 *
 * @param hWnd GUI窗口句柄,用于接收消息通知
 *
 * 【启动流程】
 * 1. 保存窗口句柄
 * 2. 创建TCP套接字
 * 3. 创建UDP套接字
 * 4. 绑定UDP本地端口(固定端口便于NAT映射)
 * 5. 启动通信线程
 * 6. 启动线程池
 *
 * @return 1 成功, 0 失败
 */
int UDPPassClient::Invoke(HWND hWnd)
{
	m_hWnd = hWnd;

	// 创建TCP套接字
	m_tcpSock = socket(AF_INET, SOCK_STREAM, 0);
	if (m_tcpSock == -1)
	{
		printf("%s(%d):%s socket error tcp (%d) %s\n", __FILE__, __LINE__, __FUNCTION__, errno, strerror(errno));
		return 0;
	}

	// 创建UDP套接字
	m_udpSock = socket(AF_INET, SOCK_DGRAM, 0);
	if (m_udpSock == -1)
	{
		printf("%s(%d):%s socket error udp (%d) %s\n", __FILE__, __LINE__, __FUNCTION__, errno, strerror(errno));
		return 0;
	}

	// 绑定UDP本地端口
	// 【重要】固定本地端口,使NAT映射更稳定
	sockaddr_in localAddr{};
	localAddr.sin_family = AF_INET;
	localAddr.sin_addr.s_addr = 0;          // 绑定所有网卡
	localAddr.sin_port = 12345;             // [=======PORT======] 控制端使用12345端口
	if (bind(m_udpSock, (sockaddr*)&localAddr, sizeof(sockaddr_in)) == -1)
	{
		printf("%s(%d):%s socket error udp (%d) %s\n", __FILE__, __LINE__, __FUNCTION__, errno, strerror(errno));
		return 0;
	}

	// 启动通信线程
	m_thpool.DispatchWork(CMWork(this, (MT_FUNC)&UDPPassClient::ThreadUdpProc));
	m_thpool.DispatchWork(CMWork(this, (MT_FUNC)&UDPPassClient::ThreadTcpProc));
	m_thpool.Invoke();

	return 1;
}

/**
 * @brief 处理UDP数据包 - 处理P2P通信数据
 *
 * @param pack 接收到的数据包
 * @param addr 发送方地址(被控端的地址)
 *
 * P2P连接建立后,被控端会通过UDP返回响应数据。
 * 例如文件列表、屏幕截图等。
 */
void UDPPassClient::DealUdp(CPacket& pack, sockaddr_in& addr)
{
	int a = 0;

	// 处理命令2的响应(文件列表)
	if (pack.nCmd == 2)
	{
		TRACE("udp消息:%s\r\n", pack.sData.c_str());
		MessageBox(NULL, _T("hello"), _T("收取udp消息"), MB_OK);
	}
}

/**
 * @brief 处理TCP数据包 - 处理服务器发来的控制消息
 *
 * @param pack 接收到的数据包
 *
 * 【处理的命令】
 * - 102: 在线用户列表
 * - 105: 被控端的公网地址(准备打洞)
 */
void UDPPassClient::DealTcp(CPacket& pack)
{
	switch (pack.nCmd)
	{
		/**
		 * 【命令102】收到在线用户列表
		 *
		 * 数据格式:
		 * sData = [MUserInfo_自己] [MUserInfo_用户2] [MUserInfo_用户3] ...
		 *
		 * 处理流程:
		 * 1. 如果数据为空,清空在线列表
		 * 2. 解析用户列表
		 * 3. 第一个是自己的信息(保存公网地址)
		 * 4. 后续是其他在线用户(添加到m_mapAddrs)
		 * 5. 向GUI发送消息,刷新显示
		 */
		case 102:
		{
			if (pack.sData.size() == 0)
			{
				// 空列表(只有自己在线)
				m_mapAddrs.clear();
				// 通知GUI刷新(参数1表示列表为空)
				SendMessage(m_hWnd, (WM_USER + 10), 1, NULL);
				break;
			}

			// 解析用户列表
			std::vector<MUserInfo> m_vecSockAddrs;
			m_vecSockAddrs.resize(pack.sData.size() / sizeof(MUserInfo));
			memcpy(m_vecSockAddrs.data(), pack.sData.c_str(), pack.sData.size());

			// 第一个是自己的信息(包含公网地址)
			// 保存自己的公网地址信息
			memcpy(&m_currentUser, &m_vecSockAddrs.at(0), sizeof(MUserInfo));

			// 后续是其他在线用户,添加到映射表
			for (int i = 1; i < m_vecSockAddrs.size(); i++)
			{
				m_mapAddrs.insert(std::pair<long long, MUserInfo>(m_vecSockAddrs.at(i).id, m_vecSockAddrs.at(i)));
			}

			// 通知GUI刷新在线列表
			SendMessage(m_hWnd, (WM_USER + 10), NULL, NULL);
			break;
		}

		/**
		 * 【命令105】收到被控端的公网地址 - 准备打洞
		 *
		 * 当我们请求连接某个被控端时,服务器会:
		 * 1. 把被控端的公网地址发给我们(这个命令)
		 * 2. 把我们的公网地址发给被控端
		 *
		 * 收到后,我们需要:
		 * 1. 保存被控端的地址
		 * 2. 启动打洞线程,向被控端发送UDP包
		 */
		case 105:
		{
			// 保存被控端的地址信息
			m_udpConectPack = pack;

			// 启动打洞线程
			m_thpool.DispatchWork(CMWork(this, (MT_FUNC)&UDPPassClient::ThreadUDPPass));
			break;
		}
	}
}

/**
 * @brief 获取在线用户列表(供GUI使用)
 *
 * @return 在线用户映射表的引用
 *
 * GUI组件可以通过此方法获取当前在线的被控端列表,
 * 然后在界面上显示供用户选择。
 */
std::map<long long, MUserInfo>& UDPPassClient::GetMapAddrs()
{
	return m_mapAddrs;
}

/**
 * @brief 请求连接指定的被控端
 *
 * @param id 目标被控端的ID
 *
 * 【工作流程】
 * 1. 检查目标用户是否在线
 * 2. 构造ConnectIds结构{自己的ID, 目标ID}
 * 3. 发送命令104到中继服务器
 *
 * 【后续流程】(由服务器和其他线程处理)
 * 4. 服务器收到后,将双方地址互相告知(命令105)
 * 5. 收到对方地址后,DealTcp会启动ThreadUDPPass进行打洞
 * 6. 打洞成功后,P2P连接建立
 *
 * @example
 * @code
 *     // 用户双击GUI中的某个被控端
 *     void OnUserDoubleClick(MUserInfo& user) {
 *         client.RequestConnect(user.id);
 *     }
 * @endcode
 */
void UDPPassClient::RequestConnect(long long id)
{
	// 检查目标用户是否在线
	std::map<long long, MUserInfo>::iterator it = m_mapAddrs.find(id);
	if (it == m_mapAddrs.end()) return;  // 用户不在线

	// 构造连接请求
	ConnectIds ids{ m_currentUser.id, id };  // {自己的ID, 目标ID}
	CPacket pack(104, (BYTE*)&ids, sizeof(ids));

	// 通过TCP发送给服务器
	send(m_tcpSock, (char*)pack.Data(), pack.Size(), 0);
}

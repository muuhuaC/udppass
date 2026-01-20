/**
 * @file UDPPassNetWork.cpp
 * @brief UDP穿透中继服务器实现
 *
 * 本文件实现了UDP穿透中继服务器的核心逻辑,包括:
 * - 客户端注册与公网地址获取
 * - 在线用户列表维护
 * - P2P连接协调(UDP打洞)
 * - 心跳保活机制
 */

#include "UDPPassNetWork.h"
#include "Common.h"
#include <list>

/**
 * @brief TCP监听线程 - 接受新的TCP连接
 *
 * 【工作流程】
 * 1. 循环调用accept等待客户端连接
 * 2. 收到新连接后,将客户端socket分配给ThreadTcpClnt处理
 * 3. 每个客户端由独立线程处理,实现并发
 *
 * @return -1 线程退出
 */
int UDPPassNetWork::ThreadTcpProc()
{
	// 循环接受客户端连接
	while (!m_stop)
	{
		sockaddr_in clnt_addr{};
		socklen_t   clnt_addr_len{ sizeof(clnt_addr) };

		// accept阻塞等待新连接
		// 返回的clntSock是与该客户端通信的专用套接字
		int clntSock = accept(m_tcpSock, (sockaddr*)(&clnt_addr), &clnt_addr_len);

		// 将客户端套接字分配给新线程处理
		// reinterpret_cast<void*>(clntSock) 将int转为void*传递给线程函数
		m_thpool.DispatchWork(CMWork(this, (MT_FUNC2)&UDPPassNetWork::ThreadTcpClnt, reinterpret_cast<void*>(clntSock)));
	}

	return -1;
}

/**
 * @brief UDP监听线程 - 接收UDP数据包
 *
 * 【工作流程】
 * 1. 循环调用recvfrom接收UDP数据
 * 2. 解析数据包并调用DealUdp处理
 *
 * 【关键点 - 获取客户端公网地址】
 * recvfrom的clnt_addr参数会被填充为发送方的地址。
 * 当客户端在NAT后面时,这个地址是NAT转换后的公网地址!
 * 这是UDP穿透能够工作的关键。
 *
 * @return -1 线程退出
 */
int UDPPassNetWork::ThreadUdpProc()
{
	// 循环接收UDP数据包
	while (!m_stop)
	{
		char        buf[1024]{};
		sockaddr_in clnt_addr{};                    // 【重要】将存储发送方的公网地址
		socklen_t   clnt_addr_len{ sizeof(clnt_addr) };

		// recvfrom接收UDP数据,同时获取发送方地址
		// clnt_addr会被填充为发送方的地址(经过NAT转换后的公网地址)
		ssize_t ret = recvfrom(m_udpSock, buf, 1024, 0, (sockaddr*)(&clnt_addr), &clnt_addr_len);

		// 解析数据包
		int len = (int)ret;
		CPacket pack = CPacket((unsigned char*)buf, len);
		if (len <= 0)
		{
			printf("%s(%d):%s packet parse error (%d) %s\n", __FILE__, __LINE__, __FUNCTION__, errno, strerror(errno));
			continue;
		}

		// 处理数据包,传入客户端的公网地址
		DealUdp(pack, clnt_addr);
	}
	return -1;
}

/**
 * @brief 处理单个TCP客户端的线程函数
 *
 * @param arg 客户端套接字描述符(int转为void*传入)
 *
 * 【工作流程】
 * 1. 循环recv接收该客户端的数据
 * 2. 解析数据包并调用DealTcp处理
 * 3. 当recv返回<=0时,表示连接断开,清理用户并退出
 *
 * @return -1 线程退出
 */
int UDPPassNetWork::ThreadTcpClnt(void* arg)
{
	// 从void*还原客户端套接字
	int sock = (int)(long long)arg;

	while (true)
	{
		char buf[1024]{};

		// recv接收数据(阻塞)
		ssize_t ret = recv(sock, buf, sizeof(buf), 0);
		if (ret <= 0)
		{
			// 连接断开,清理工作
			close(sock);                  // 关闭套接字
			EraseAddrBySocket(sock);      // 从在线列表删除该用户
			SendAddrs();                  // 通知其他用户更新列表
			break;
		}

		// 解析数据包
		int len = (int)ret;
		CPacket pack = CPacket((unsigned char*)buf, len);
		if (len <= 0)
		{
			printf("%s(%d):%s packet parse error (%d) %s\n", __FILE__, __LINE__, __FUNCTION__, errno, strerror(errno));
			continue;
		}

		// 处理数据包
		DealTcp(pack, sock);
	}

	return -1;
}

/**
 * @brief 构造函数 - 初始化服务器地址
 *
 * @param ip      绑定的IP地址(通常"0.0.0.0"表示监听所有网卡)
 * @param tcpPort TCP端口号
 * @param udpPort UDP端口号
 */
UDPPassNetWork::UDPPassNetWork(const std::string& ip, short tcpPort, short udpPort)
	: m_udpServAddr()
	, m_tcpServAddr()
	, m_udpSock(-1)
	, m_tcpSock(-1)
	, m_thpool(10)  // 创建10个工作线程的线程池
{
	m_stop = true;

	// 配置TCP服务器地址
	memset(&m_tcpServAddr, 0, sizeof(m_tcpServAddr));
	m_tcpServAddr.sin_family = AF_INET;                      // IPv4
	m_tcpServAddr.sin_addr.s_addr = inet_addr("0.0.0.0");    // 监听所有网卡
	m_tcpServAddr.sin_port = htons(tcpPort);                 // 端口号(网络字节序)

	// 配置UDP服务器地址
	memset(&m_udpServAddr, 0, sizeof(m_udpServAddr));
	m_udpServAddr.sin_family = AF_INET;
	m_udpServAddr.sin_addr.s_addr = inet_addr(ip.c_str());
	m_udpServAddr.sin_port = htons(udpPort);
}

/**
 * @brief 析构函数 - 关闭所有套接字和连接
 */
UDPPassNetWork::~UDPPassNetWork()
{
	m_stop = true;

	// 关闭所有客户端的TCP连接
	for (std::map<long long, MUserInfo>::iterator it = m_mapAddrs.begin(); it != m_mapAddrs.end(); it++)
	{
		close(it->second.tcpSock);
	}

	// 关闭服务器套接字
	close(m_tcpSock);
	close(m_udpSock);
}

/**
 * @brief 启动中继服务器
 *
 * 【启动流程】
 * 1. 创建TCP套接字 -> 绑定 -> 监听
 * 2. 创建UDP套接字 -> 绑定
 * 3. 启动TCP监听线程
 * 4. 启动UDP监听线程
 * 5. 启动线程池
 *
 * @return 0 成功启动
 */
int UDPPassNetWork::Invoke()
{
	m_stop = false;

	// ========== 初始化TCP套接字 ==========
	m_tcpSock = socket(AF_INET, SOCK_STREAM, 0);  // 创建TCP套接字
	if (m_tcpSock == -1)
	{
		printf("%s(%d):%s socket error tcp (%d) %s\n", __FILE__, __LINE__, __FUNCTION__, errno, strerror(errno));
		return 0;
	}

	// 绑定TCP地址
	if (bind(m_tcpSock, (struct sockaddr*)&m_tcpServAddr, sizeof(struct sockaddr_in)) == -1)
	{
		close(m_tcpSock);
		printf("%s(%d):%s socket error tcp (%d) %s\n", __FILE__, __LINE__, __FUNCTION__, errno, strerror(errno));
		return 0;
	}

	// 开始监听(最大等待队列长度为5)
	if (listen(m_tcpSock, 5) == -1)
	{
		close(m_tcpSock);
		printf("%s(%d):%s socket error tcp (%d) %s\n", __FILE__, __LINE__, __FUNCTION__, errno, strerror(errno));
		return 0;
	}

	// ========== 初始化UDP套接字 ==========
	m_udpSock = socket(AF_INET, SOCK_DGRAM, 0);  // 创建UDP套接字
	if (m_udpSock == -1)
	{
		printf("%s(%d):%s socket error (%d) %s\n", __FILE__, __LINE__, __FUNCTION__, errno, strerror(errno));
		return 0;
	}

	// 绑定UDP地址
	if (bind(m_udpSock, (struct sockaddr*)&m_udpServAddr, sizeof(struct sockaddr_in)) == -1)
	{
		close(m_udpSock);
		printf("%s(%d):%s socket error (%d) %s\n", __FILE__, __LINE__, __FUNCTION__, errno, strerror(errno));
		return 0;
	}

	// ========== 启动工作线程 ==========
	// 分配UDP监听任务
	m_thpool.DispatchWork(CMWork(this, (MT_FUNC)&UDPPassNetWork::ThreadUdpProc));
	// 分配TCP监听任务
	m_thpool.DispatchWork(CMWork(this, (MT_FUNC)&UDPPassNetWork::ThreadTcpProc));
	// 启动线程池
	m_thpool.Invoke();

	return 0;
}

/**
 * @brief 处理UDP数据包 - UDP穿透的核心逻辑
 *
 * @param pack      接收到的数据包
 * @param clnt_addr 客户端地址(NAT转换后的公网地址)
 *
 * 【命令处理】
 * - 101: 客户端上线注册
 * - 103: 心跳保活
 * - 104: P2P连接请求(UDP打洞协调)
 *
 * @return 0 处理成功
 */
int UDPPassNetWork::DealUdp(CPacket& pack, sockaddr_in& clnt_addr)
{
	switch (pack.nCmd)
	{
		/**
		 * 【命令101】客户端上线注册
		 *
		 * 这是UDP穿透最关键的一步!
		 * 客户端发送UDP包到公网服务器时,经过NAT,服务器看到的源地址
		 * 就是客户端的公网地址。我们需要记录这个地址用于后续的穿透。
		 *
		 * 【NAT映射原理】
		 * 客户端(192.168.1.100:12345) --NAT--> 公网(203.0.113.50:54321) --> 服务器
		 * 服务器从clnt_addr获取的是 203.0.113.50:54321,这就是穿透需要的地址!
		 */
		case 101:
		{
			{
				// ===== 从UDP包的源地址提取客户端的公网IP和端口 =====
				char ip[16]{};
				short port{};

				// 将网络字节序的IP地址转换为点分十进制字符串
				int intIp = (clnt_addr.sin_addr.s_addr);
				unsigned char* pCharIp = (unsigned char*)&intIp;
				sprintf(ip, "%d.%d.%d.%d", pCharIp[0], pCharIp[1], pCharIp[2], pCharIp[3]);

				// 获取端口号(从网络字节序转换为主机字节序)
				port = ntohs(clnt_addr.sin_port);

				// 从数据包中获取用户ID
				long long id = *(long long*)pack.sData.c_str();

				// ===== 更新或添加用户信息 =====
				m_mutex.lock();
				std::map<long long, MUserInfo>::iterator find = m_mapAddrs.find(id);

				if (find != m_mapAddrs.end())
				{
					// 用户已存在,更新公网地址(可能NAT映射变化了)
					memcpy(find->second.ip, ip, 16);
					find->second.port = port;
					SendAddrs();  // 广播更新后的用户列表
					printf("(exist)udp online :%s\n", ip);
				}
				else
				{
					// 新用户,添加到在线列表
					MUserInfo mInfo(ip, port);
					mInfo.id = id;
					m_mapAddrs.insert(std::pair<long long, MUserInfo>(mInfo.id, mInfo));
					printf("udp online :%s\n", ip);
				}
				m_mutex.unlock();

				// 发送确认响应给客户端
				CPacket ackPack(101);
				sendto(m_udpSock, ackPack.Data(), ackPack.Size(), 0, (sockaddr*)&clnt_addr, sizeof(sockaddr_in));
			}
			break;
		}

		/**
		 * 【命令103】心跳保活
		 *
		 * 客户端定期发送心跳包,有两个目的:
		 * 1. 维持NAT映射不过期(NAT映射通常30秒-2分钟过期)
		 * 2. 让服务器知道客户端还活着
		 */
		case 103:
		{
			unsigned long long id = 0;
			memcpy(&id, pack.sData.c_str(), sizeof(long long));
			std::map<long long, MUserInfo>::iterator it = m_mapAddrs.find(id);
			if (it != m_mapAddrs.end())
			{
				// 更新最后活跃时间(毫秒级时间戳)
				struct timeval tv;
				gettimeofday(&tv, NULL);
				it->second.last = tv.tv_sec * 1000 + tv.tv_usec / 1000;
			}
			break;
		}

		/**
		 * 【命令104】P2P连接请求 - UDP打洞的核心
		 *
		 * 当控制端想要连接被控端时,发送此命令。
		 * 服务器收到后,将双方的公网地址互相告知(命令105)。
		 * 双方收到对方地址后,各自向对方发送UDP包进行"打洞"。
		 *
		 * 【打洞原理】
		 *
		 *   控制端A                 中继服务器                被控端B
		 *       │                       │                       │
		 *       │── 连接请求(104) ─────►│                       │
		 *       │   {A的ID, B的ID}      │                       │
		 *       │                       │                       │
		 *       │◄── B的公网地址(105) ──│── A的公网地址(105) ──►│
		 *       │                       │                       │
		 *       │                       │                       │
		 *       │═══════════ 互相发UDP包打洞 ═══════════════════►│
		 *       │                       │                       │
		 *
		 * 因为双方之前都向服务器发过UDP包,各自的NAT都记录了出站规则。
		 * 现在双方互发UDP包时,NAT会认为是之前通信的"响应",从而放行。
		 */
		case 104:
		{
			// 解析连接请求:获取两个要连接的用户ID
			ConnectIds ids;
			memcpy(&ids, pack.sData.c_str(), sizeof(ConnectIds));

			// 查找两个用户的信息
			std::map<long long, MUserInfo>::iterator it0 = m_mapAddrs.find(ids.id0);
			std::map<long long, MUserInfo>::iterator it1 = m_mapAddrs.find(ids.id1);
			ssize_t ret = 0;

			if ((it0 != m_mapAddrs.end()) && (it1 != m_mapAddrs.end()))
			{
				// 两个用户都在线,构造对方的地址信息

				// 构造用户1的地址(发送给用户0)
				sockaddr_in addr0{}, addr1{};
				addr0.sin_family = AF_INET;
				addr0.sin_addr.s_addr = inet_addr(it0->second.ip);
				addr0.sin_port = htons(it0->second.port);
				addr1.sin_family = AF_INET;
				addr1.sin_addr.s_addr = inet_addr(it1->second.ip);
				addr1.sin_port = htons(it1->second.port);

				// 准备发送的数据包:
				// sendPack0 发给用户0,包含用户1的地址
				// sendPack1 发给用户1,包含用户0的地址
				MUserInfo mInfo0(it1->second.ip, it1->second.port);  // 用户1的地址
				MUserInfo mInfo1(it0->second.ip, it0->second.port);  // 用户0的地址
				CPacket sendPack0(105, (unsigned char*)&mInfo0, sizeof(MUserInfo));
				CPacket sendPack1(105, (unsigned char*)&mInfo1, sizeof(MUserInfo));

				// 通过UDP发送对方地址给双方
				ret = sendto(m_udpSock, sendPack0.Data(), sendPack0.Size(), 0, (sockaddr*)&addr0, sizeof(sockaddr_in));
				if (ret <= 0)
				{
					printf("%s(%d):%s hu xiang lian jie error (%d) %s\n", __FILE__, __LINE__, __FUNCTION__, errno, strerror(errno));
					break;
				}
				ret = sendto(m_udpSock, sendPack1.Data(), sendPack1.Size(), 0, (sockaddr*)&addr1, sizeof(sockaddr_in));
				if (ret <= 0)
				{
					printf("%s(%d):%s hu xiang lian jie error (%d) %s\n", __FILE__, __LINE__, __FUNCTION__, errno, strerror(errno));
					break;
				}
			}
			else
			{
				// 有用户不在线,发送失败通知(命令106)
				CPacket sendPack(106);
				ret = sendto(m_udpSock, sendPack.Data(), sendPack.Size(), 0, (sockaddr*)&clnt_addr, sizeof(sockaddr_in));
				if (ret <= 0)
				{
					printf("%s(%d):%s hu xiang lian jie error (%d) %s\n", __FILE__, __LINE__, __FUNCTION__, errno, strerror(errno));
					break;
				}
			}
			break;
		}
	}
	return 0;
}

/**
 * @brief 处理TCP数据包
 *
 * @param pack 接收到的数据包
 * @param sock 客户端TCP套接字
 *
 * TCP通道主要用于传输可靠的控制信息,与UDP通道配合使用。
 *
 * @return 0 处理成功
 */
int UDPPassNetWork::DealTcp(CPacket& pack, int sock)
{
	switch (pack.nCmd)
	{
		/**
		 * 【命令101】客户端上线注册(TCP通道)
		 *
		 * 与UDP的101类似,但通过TCP传输。
		 * TCP注册主要记录用户的TCP套接字,用于后续可靠消息推送。
		 */
		case 101:
		{
			MUserInfo mInfo("", 0);
			memcpy(&mInfo, pack.sData.c_str(), pack.sData.size());
			mInfo.tcpSock = sock;  // 记录TCP套接字

			m_mutex.lock();
			std::map<long long, MUserInfo>::iterator find_ = m_mapAddrs.find(mInfo.id);

			if (find_ != m_mapAddrs.end())
			{
				// 用户已存在(通过UDP注册过),更新TCP套接字信息
				// 保留之前通过UDP获取的公网IP和端口
				MUserInfo tmp = find_->second;
				memcpy(&find_->second, &mInfo, sizeof(MUserInfo));
				memcpy(find_->second.ip, tmp.ip, 16);      // 保留公网IP
				find_->second.port = tmp.port;             // 保留公网端口
				printf("already exist:%s %d\n", mInfo.ip, ntohs(mInfo.port));
				SendAddrs();  // 广播用户列表
			}
			else
			{
				// 新用户(可能UDP包还没到),先记录
				m_mapAddrs.insert(std::pair<long long, MUserInfo>(mInfo.id, mInfo));
				printf("map size:%d  mInfo.id:%lld\n", m_mapAddrs.size(), mInfo.id);
			}
			m_mutex.unlock();
			break;
		}

		/**
		 * 【命令103】心跳保活(TCP通道)
		 */
		case 103:
		{
			unsigned long long id = 0;
			memcpy(&id, pack.sData.c_str(), sizeof(long long));
			std::map<long long, MUserInfo>::iterator it = m_mapAddrs.find(id);
			if (it != m_mapAddrs.end())
			{
				// 更新最后活跃时间
				struct timeval tv;
				gettimeofday(&tv, NULL);
				it->second.last = tv.tv_sec * 1000 + tv.tv_usec / 1000;
			}
			break;
		}

		/**
		 * 【命令104】P2P连接请求(TCP通道)
		 *
		 * 与UDP的104类似,但通过TCP可靠传输。
		 * 响应也通过TCP发送,确保双方都能收到对方的地址。
		 */
		case 104:
		{
			ConnectIds ids;
			memcpy(&ids, pack.sData.c_str(), sizeof(ConnectIds));

			std::map<long long, MUserInfo>::iterator it0 = m_mapAddrs.find(ids.id0);
			std::map<long long, MUserInfo>::iterator it1 = m_mapAddrs.find(ids.id1);
			ssize_t ret = 0;

			if ((it0 != m_mapAddrs.end()) && (it1 != m_mapAddrs.end()))
			{
				// 构造对方的地址信息
				MUserInfo mInfo0(it1->second.ip, it1->second.port);
				MUserInfo mInfo1(it0->second.ip, it0->second.port);
				CPacket sendPack0(105, (unsigned char*)&mInfo0, sizeof(MUserInfo));
				CPacket sendPack1(105, (unsigned char*)&mInfo1, sizeof(MUserInfo));

				// 通过TCP发送(使用各自的tcpSock)
				ret = send(it0->second.tcpSock, sendPack0.Data(), sendPack0.Size(), 0);
				if (ret <= 0)
				{
					printf("%s(%d):%s hu xiang lian jie error (%d) %s\n", __FILE__, __LINE__, __FUNCTION__, errno, strerror(errno));
					break;
				}
				ret = send(it1->second.tcpSock, sendPack1.Data(), sendPack1.Size(), 0);
				if (ret <= 0)
				{
					printf("%s(%d):%s hu xiang lian jie error (%d) %s\n", __FILE__, __LINE__, __FUNCTION__, errno, strerror(errno));
					break;
				}
			}
			else
			{
				// 发送失败通知
				CPacket sendPack(106);
				ret = send(m_tcpSock, sendPack.Data(), sendPack.Size(), 0);
				if (ret <= 0)
				{
					printf("%s(%d):%s hu xiang lian jie error (%d) %s\n", __FILE__, __LINE__, __FUNCTION__, errno, strerror(errno));
					break;
				}
			}
			break;
		}
	}

	return 0;
}

/**
 * @brief 向所有在线用户广播用户列表
 *
 * 【调用时机】
 * - 新用户上线
 * - 用户离线
 * - 用户地址更新
 *
 * 【发送内容】
 * 对每个用户发送命令102,数据包含:
 * - 如果只有1个用户在线:发送空列表(命令102,无数据)
 * - 如果有多个用户:发送用户列表(第一个是自己,后面是其他人)
 *
 * @return 0 成功
 */
int UDPPassNetWork::SendAddrs()
{
	printf("devices:%lld\n", m_mapAddrs.size());

	// 遍历所有在线用户,逐个发送
	for (std::map<long long, MUserInfo>::iterator it = m_mapAddrs.begin(); it != m_mapAddrs.end(); it++)
	{
		if (m_mapAddrs.size() > 1)
		{
			// 多个用户在线,发送完整列表
			CPacket pack = GetSendAddr(it->first);
			send(it->second.tcpSock, pack.Data(), pack.Size(), 0);
		}
		else
		{
			// 只有自己在线,发送空列表
			CPacket pack(102);
			send(it->second.tcpSock, pack.Data(), pack.Size(), 0);
		}
	}
	return 0;
}

/**
 * @brief 在线检测线程 - 定期检查用户心跳
 *
 * 【工作流程】
 * 每3秒检查一次所有用户的最后心跳时间。
 * 如果超过5秒没有心跳,认为用户离线,从列表中删除。
 *
 * @return -1 线程退出
 */
int UDPPassNetWork::TestOnline()
{
	while (!m_stop)
	{
		if (m_mapAddrs.size() > 0)
		{
			bool isUpdate = false;

			for (std::map<long long, MUserInfo>::iterator it = m_mapAddrs.begin(); it != m_mapAddrs.end(); it++)
			{
				// 获取当前时间(毫秒)
				struct timeval tv;
				gettimeofday(&tv, NULL);
				long long tick = tv.tv_sec * 1000 + tv.tv_usec / 1000;

				// 检查是否超过5秒没有心跳
				if (tick - it->second.last > (5000))
				{
					m_mapAddrs.erase(it);  // 删除离线用户
					isUpdate = true;
				}
			}

			// 如果有用户离线,广播更新后的列表
			if (isUpdate)
			{
				SendAddrs();
			}
		}

		// 每3秒检查一次
		usleep(1000 * 1000 * 3);
	}
	return 0;
}

/**
 * @brief 构造发送给指定用户的在线列表数据包
 *
 * @param id 目标用户ID
 * @return 命令102数据包,包含用户列表
 *
 * 【数据格式】
 * sData = [MUserInfo_自己] [MUserInfo_用户2] [MUserInfo_用户3] ...
 *
 * 第一个是目标用户自己的信息,这样客户端可以知道自己的公网地址。
 * 后面是其他在线用户的信息。
 */
CPacket UDPPassNetWork::GetSendAddr(long long id)
{
	std::map<long long, MUserInfo>::iterator find = m_mapAddrs.find(id);
	if (find != m_mapAddrs.end())
	{
		int pos = 0;

		// 分配足够的空间存储所有用户信息
		std::unique_ptr<char> data(new char[m_mapAddrs.size() * sizeof(MUserInfo)]);

		// 第一个位置放自己的信息
		memcpy(data.get() + (pos * sizeof(MUserInfo)), &find->second, sizeof(MUserInfo));
		pos++;

		// 后面放其他用户的信息
		for (std::map<long long, MUserInfo>::iterator it = m_mapAddrs.begin(); it != m_mapAddrs.end(); it++)
		{
			if (it != find)  // 跳过自己
			{
				memcpy(data.get() + (pos * sizeof(MUserInfo)), &it->second, sizeof(MUserInfo));
				pos++;
			}
		}

		return CPacket(102, (unsigned char*)data.get(), (uint32_t)(m_mapAddrs.size() * sizeof(MUserInfo)));
	}
	return CPacket(-1);  // 用户不存在
}

/**
 * @brief 根据TCP套接字删除用户
 *
 * @param sock 要删除用户的TCP套接字
 *
 * 【调用时机】
 * TCP连接断开时调用,清理离线用户
 */
void UDPPassNetWork::EraseAddrBySocket(int sock)
{
	m_mutex.lock();
	for (std::map<long long, MUserInfo>::iterator it = m_mapAddrs.begin(); it != m_mapAddrs.end(); it++)
	{
		if (it->second.tcpSock == sock)
		{
			m_mapAddrs.erase(it);
			break;
		}
	}
	m_mutex.unlock();
}

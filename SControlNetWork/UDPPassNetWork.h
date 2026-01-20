/**
 * @file UDPPassNetWork.h
 * @brief UDP穿透中继服务器 - 部署在公网,协调NAT后的客户端建立P2P连接
 *
 * ============================================================================
 *                          中继服务器在UDP穿透中的角色
 * ============================================================================
 *
 * 【核心职责】
 * 中继服务器是UDP穿透的"媒人",它必须部署在公网(有公网IP),负责:
 * 1. 接收客户端的注册请求,记录其公网IP:端口
 * 2. 维护在线用户列表,通过心跳检测剔除离线用户
 * 3. 当客户端A想连接客户端B时,将双方的公网地址互相告知
 * 4. 双方收到对方地址后,各自发送UDP包进行"打洞"
 *
 * 【网络拓扑】
 *
 *                        ┌─────────────────────────┐
 *                        │   UDPPassNetWork        │
 *                        │   (公网中继服务器)        │
 *                        │                         │
 *                        │  TCP端口: 接收控制命令    │
 *                        │  UDP端口: 接收穿透请求    │
 *                        └───────────┬─────────────┘
 *                                    │
 *                    ┌───────────────┼───────────────┐
 *                    │               │               │
 *              ┌─────▼─────┐   ┌─────▼─────┐   ┌─────▼─────┐
 *              │   NAT A   │   │   NAT B   │   │   NAT C   │
 *              │ (路由器)   │   │ (路由器)   │   │ (路由器)   │
 *              └─────┬─────┘   └─────┬─────┘   └─────┬─────┘
 *                    │               │               │
 *              ┌─────▼─────┐   ┌─────▼─────┐   ┌─────▼─────┐
 *              │ 被控端     │   │ 控制端    │   │ 被控端    │
 *              │ (Server)  │   │ (Client)  │   │ (Server)  │
 *              └───────────┘   └───────────┘   └───────────┘
 *
 * 【双通道设计】
 *
 *   客户端                    中继服务器
 *      │                          │
 *      │◄─────── TCP ────────────►│  可靠通道: 用户列表、连接请求
 *      │                          │
 *      │◄─────── UDP ────────────►│  穿透通道: 注册、心跳、打洞协调
 *      │                          │
 *
 * TCP通道: 保证消息可靠送达,用于传输重要的控制信息
 * UDP通道: 用于NAT穿透,因为UDP的无连接特性更容易穿透NAT
 *
 * ============================================================================
 */

#pragma once

#include <cstdio>
#include <iostream>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include <sys/types.h>
#include <arpa/inet.h>
#include <memory>
#include <vector>
#include <sys/time.h>
#include <map>
#include <mutex>
#include "Common.h"
#include "MThread.h"

/**
 * @class UDPPassNetWork
 * @brief UDP穿透中继服务器类
 *
 * 【完整的穿透流程】
 *
 * 阶段1: 客户端注册
 * ─────────────────────────────────────────────────────────────────
 *   被控端(Server)                中继服务器              控制端(Client)
 *        │                            │                        │
 *   (1)  │── TCP连接 + 注册(101) ────►│                        │
 *        │   携带MUserInfo            │                        │
 *        │                            │                        │
 *   (2)  │── UDP注册(101) ───────────►│                        │
 *        │   NAT记录出站映射           │                        │
 *        │   服务器获取公网地址         │                        │
 *        │                            │                        │
 *        │                            │◄── TCP连接 + 注册(101) ─│  (3)
 *        │                            │                        │
 *        │                            │◄── UDP注册(101) ───────│  (4)
 *        │                            │                        │
 *   (5)  │◄── 在线列表(102) ──────────│─── 在线列表(102) ──────►│  (6)
 *        │                            │                        │
 *
 * 阶段2: 建立P2P连接
 * ─────────────────────────────────────────────────────────────────
 *   被控端(Server)                中继服务器              控制端(Client)
 *        │                            │                        │
 *        │                            │◄── 连接请求(104) ──────│  (7)
 *        │                            │    ConnectIds{A,B}     │
 *        │                            │                        │
 *   (8)  │◄── 对方地址(105) ──────────│─── 对方地址(105) ──────►│  (9)
 *        │    MUserInfo(控制端)        │    MUserInfo(被控端)    │
 *        │                            │                        │
 *  (10)  │◄═══════════════════════════════════════════════════►│  (11)
 *        │         双方互发UDP打洞包(123),建立P2P连接            │
 *        │                            │                        │
 *
 * 阶段3: 心跳保活
 * ─────────────────────────────────────────────────────────────────
 *        │                            │                        │
 *        │── 心跳(103) ──────────────►│◄── 心跳(103) ──────────│
 *        │   每1秒发送一次             │    维持NAT映射不过期     │
 *        │                            │                        │
 */
class UDPPassNetWork : public CMFuncBase
{
private:
	/**
	 * @brief 在线用户映射表 <用户ID, 用户信息>
	 *
	 * 存储所有已注册的客户端信息,包括:
	 * - 用户唯一ID
	 * - 公网IP和端口(NAT映射后的地址)
	 * - TCP套接字(用于发送控制消息)
	 * - 最后心跳时间(用于检测离线)
	 *
	 * @note 这是UDP穿透的核心数据结构
	 * @note 当客户端请求连接时,从这里查找目标用户的公网地址
	 */
	std::map<long long, MUserInfo>	m_mapAddrs;

	/**
	 * @brief UDP服务器地址结构
	 * @note 用于绑定UDP监听端口
	 */
	sockaddr_in						m_udpServAddr;

	/**
	 * @brief TCP服务器地址结构
	 * @note 用于绑定TCP监听端口
	 */
	sockaddr_in						m_tcpServAddr;

	/**
	 * @brief UDP套接字描述符
	 * @note 用于接收客户端的UDP注册包和心跳包
	 * @note 客户端发送UDP包时,NAT会记录映射,服务器从包的源地址获取公网地址
	 */
	int								m_udpSock;

	/**
	 * @brief TCP套接字描述符
	 * @note 用于监听TCP连接,接收控制命令
	 */
	int								m_tcpSock;

	/**
	 * @brief 线程池,用于并发处理多个客户端
	 */
	CMThreadPool					m_thpool;

	/**
	 * @brief 服务器停止标志(原子变量,线程安全)
	 */
	std::atomic<bool>				m_stop;

	/**
	 * @brief 互斥锁,保护m_mapAddrs的并发访问
	 */
	std::mutex						m_mutex;

private:
	/**
	 * @brief TCP监听线程主函数
	 *
	 * 【功能】
	 * 循环accept新的TCP连接,每个连接分配一个线程处理
	 *
	 * @return -1 线程退出
	 */
	int ThreadTcpProc();

	/**
	 * @brief UDP监听线程主函数
	 *
	 * 【功能】
	 * 循环recvfrom接收UDP数据包,解析后调用DealUdp处理
	 *
	 * 【关键点】
	 * recvfrom会返回发送方的地址(clnt_addr),这个地址是经过NAT转换后的公网地址!
	 * 这是获取客户端公网地址的关键步骤。
	 *
	 * @return -1 线程退出
	 */
	int ThreadUdpProc();

	/**
	 * @brief 处理单个TCP客户端的线程函数
	 *
	 * @param arg 客户端套接字描述符(通过void*传递)
	 *
	 * 【功能】
	 * 1. 循环recv接收该客户端的TCP数据
	 * 2. 解析数据包并调用DealTcp处理
	 * 3. 连接断开时,从在线列表删除该用户
	 *
	 * @return -1 线程退出
	 */
	int ThreadTcpClnt(void* arg);

	/**
	 * @brief 在线检测线程函数
	 *
	 * 【功能】
	 * 定期检查所有用户的最后心跳时间,超过5秒没有心跳的用户判定为离线
	 *
	 * 【为什么需要心跳】
	 * 1. NAT映射有过期时间(通常30秒-2分钟),需要定期发包维持
	 * 2. 检测客户端是否意外断开(如断网、崩溃)
	 *
	 * @return -1 线程退出
	 */
	int TestOnline();

	/**
	 * @brief 构造发送给指定用户的在线列表数据包
	 *
	 * @param id 目标用户ID
	 * @return 包含在线用户列表的数据包(命令102)
	 *         如果用户不存在,返回命令码为-1的空包
	 *
	 * 【数据格式】
	 * 返回的sData包含多个MUserInfo结构体:
	 * - 第一个是目标用户自己的信息(让客户端知道自己的公网地址)
	 * - 后续是其他在线用户的信息
	 */
	CPacket GetSendAddr(long long id);

	/**
	 * @brief 根据套接字删除用户信息
	 *
	 * @param sock 要删除用户的TCP套接字
	 *
	 * 【调用时机】
	 * TCP连接断开时调用,清理离线用户
	 */
	void EraseAddrBySocket(int sock);

public:
	/**
	 * @brief 构造函数
	 *
	 * @param ip      服务器绑定的IP地址(通常为"0.0.0.0"监听所有网卡)
	 * @param tcpPort TCP监听端口
	 * @param udpPort UDP监听端口
	 *
	 * @example
	 * @code
	 *     // 在公网服务器上启动中继服务
	 *     UDPPassNetWork relay("0.0.0.0", 8888, 8889);
	 *     relay.Invoke();
	 * @endcode
	 */
	UDPPassNetWork(const std::string& ip, short tcpPort, short udpPort);

	/**
	 * @brief 析构函数 - 关闭所有套接字
	 */
	~UDPPassNetWork();

	/**
	 * @brief 启动中继服务器
	 *
	 * 【启动流程】
	 * 1. 创建并绑定TCP套接字,开始监听
	 * 2. 创建并绑定UDP套接字
	 * 3. 启动TCP监听线程(ThreadTcpProc)
	 * 4. 启动UDP监听线程(ThreadUdpProc)
	 * 5. 启动线程池
	 *
	 * @return 0 成功
	 */
	int Invoke();

	/**
	 * @brief 处理UDP数据包
	 *
	 * @param pack      解析后的数据包
	 * @param clnt_addr 客户端地址(NAT映射后的公网地址!)
	 *
	 * 【处理的命令】
	 * - 101: 客户端上线注册
	 *        从clnt_addr获取公网IP:端口,存入m_mapAddrs
	 *
	 * - 103: 心跳保活
	 *        更新用户的最后活跃时间
	 *
	 * - 104: P2P连接请求
	 *        查找双方的公网地址,通过UDP发送给对方(命令105)
	 *
	 * @return 0 成功
	 */
	int DealUdp(CPacket& pack, sockaddr_in& clnt_addr);

	/**
	 * @brief 处理TCP数据包
	 *
	 * @param pack 解析后的数据包
	 * @param sock 客户端套接字
	 *
	 * 【处理的命令】
	 * - 101: 客户端上线注册(TCP通道)
	 *        记录用户信息和TCP套接字
	 *
	 * - 103: 心跳保活
	 *        更新用户的最后活跃时间
	 *
	 * - 104: P2P连接请求
	 *        查找双方的公网地址,通过TCP发送给对方(命令105)
	 *
	 * @return 0 成功
	 */
	int DealTcp(CPacket& pack, int sock);

	/**
	 * @brief 向所有在线用户广播用户列表
	 *
	 * 【调用时机】
	 * - 有新用户上线时
	 * - 有用户离线时
	 * - 用户公网地址更新时
	 *
	 * 【功能】
	 * 遍历所有在线用户,通过TCP发送最新的用户列表(命令102)
	 *
	 * @return 0 成功
	 */
	int SendAddrs();
};

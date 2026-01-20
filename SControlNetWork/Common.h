/**
 * @file Common.h
 * @brief UDP穿透核心协议定义文件
 *
 * ============================================================================
 *                              UDP穿透原理说明
 * ============================================================================
 *
 * 【问题背景】
 * 在互联网中,大多数设备都位于NAT(网络地址转换)后面,例如家庭路由器。
 * NAT会将内网IP(如192.168.1.100)转换为公网IP,但这导致外部设备无法
 * 主动连接NAT后面的设备。
 *
 * 【解决方案 - UDP打洞(UDP Hole Punching)】
 *
 *    客户端A (NAT后)          中继服务器(公网)         客户端B (NAT后)
 *         |                        |                        |
 *    (1)  |------- 注册请求 ------>|                        |
 *         |   (发UDP包,NAT记录    |                        |
 *         |    出站映射)           |                        |
 *         |                        |<------ 注册请求 -------|  (2)
 *         |                        |    (B也发UDP,NAT记录   |
 *         |                        |     出站映射)           |
 *         |                        |                        |
 *    (3)  |<--- B的公网地址 -------|------- A的公网地址 --->|  (4)
 *         |                        |                        |
 *    (5)  |==================== 直接通信 ==================>|  (6)
 *         |      (双方互发UDP包,穿透各自的NAT)               |
 *
 * 【工作流程】
 * 1. 客户端A向公网中继服务器发送UDP包,A的NAT会记录这个"出站规则"
 * 2. 客户端B也向同一个中继服务器发送UDP包,B的NAT也记录"出站规则"
 * 3. 中继服务器收到两个客户端的包后,获取到它们的公网IP:端口
 * 4. 中继服务器把B的公网地址告诉A,把A的公网地址告诉B
 * 5. A向B的公网地址发UDP包,同时B向A的公网地址发UDP包
 * 6. 由于双方的NAT之前都记录了出站规则,现在收到的包会被认为是"响应",从而放行
 *
 * 【为什么需要TCP + UDP双通道】
 * - TCP通道: 可靠传输,用于传递在线用户列表、连接请求等控制信息
 * - UDP通道: 用于NAT穿透,因为UDP无连接特性更容易穿透NAT
 *
 * ============================================================================
 *                              命令码定义说明
 * ============================================================================
 *
 * | 命令码 | 方向                | 含义                                    |
 * |--------|--------------------|-----------------------------------------|
 * | 101    | 客户端 -> 中继服务器 | 客户端上线注册(携带ID)                   |
 * | 102    | 中继服务器 -> 客户端 | 服务器下发在线用户列表                   |
 * | 103    | 客户端 -> 中继服务器 | 心跳保活包(维持NAT映射不过期)            |
 * | 104    | 客户端 -> 中继服务器 | 请求与指定用户建立P2P连接                |
 * | 105    | 中继服务器 -> 客户端 | 下发对方的公网地址(通知双方互相打洞)     |
 * | 106    | 中继服务器 -> 客户端 | 连接失败通知(对方不在线)                |
 * | 123    | 客户端 <-> 客户端   | P2P打洞包(ping)                         |
 *
 * ============================================================================
 */

#pragma once
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

#include <string>
#include <string.h>

#pragma pack(push)
#pragma pack(1)  // 1字节对齐,确保网络传输时结构体大小一致

/**
 * @def _IN_OUT_
 * @brief 标记参数既是输入参数也是输出参数
 */
#define _IN_OUT_


/**
 * @class CPacket
 * @brief 网络通信数据包类 - UDP穿透系统的核心协议封装
 *
 * 【数据包格式】(总长度 = 8 + nLength 字节)
 *
 *   ┌──────────┬──────────┬──────────┬──────────────────┬──────────┐
 *   │  nHead   │ nLength  │   nCmd   │      sData       │   nSum   │
 *   │ (2字节)  │ (4字节)  │ (2字节)  │   (可变长度)      │ (2字节)  │
 *   └──────────┴──────────┴──────────┴──────────────────┴──────────┘
 *   │<-- 固定头部 6字节 -->│<-------- nLength 字节 -------->│
 *
 * @note 使用0xFEFF作为包头魔数,用于在字节流中定位包的起始位置
 * @note nLength = sizeof(nCmd) + sizeof(sData) + sizeof(nSum)
 */
class CPacket
{
public:
	/**
	 * @brief 包头魔数,固定为0xFEFF
	 * @note 用于在字节流中识别数据包的起始位置
	 * @note 接收端通过扫描0xFEFF来定位包头
	 */
	unsigned short nHead;

	/**
	 * @brief 数据长度 = sizeof(nCmd) + sData.size() + sizeof(nSum)
	 * @note 不包含nHead和nLength本身的长度
	 */
	unsigned int nLength;

	/**
	 * @brief 命令码,标识数据包的类型和用途
	 * @see 文件头部的命令码定义说明
	 */
	unsigned short nCmd;

	/**
	 * @brief 数据载荷,存储实际传输的业务数据
	 * @note 可以是MUserInfo、ConnectIds等结构体的二进制数据
	 */
	std::string sData;

	/**
	 * @brief 校验和,所有sData字节的累加和(仅取低16位)
	 * @note 用于检测数据在传输过程中是否损坏
	 */
	unsigned short nSum;

private:
	/**
	 * @brief 序列化后的完整数据包缓冲区
	 * @note 调用Data()方法时填充此缓冲区
	 */
	std::string sOut;

public:
	/**
	 * @brief 默认构造函数
	 */
	CPacket() {}

	/**
	 * @brief 构造数据包(用于发送)
	 *
	 * @param _nCmd    命令码,标识数据包类型
	 * @param _bData   要发送的数据(可为NULL)
	 * @param _nLength 数据长度(字节数)
	 *
	 * @example 构造一个上线注册包:
	 * @code
	 *     MUserInfo userInfo;
	 *     userInfo.id = 12345;
	 *     CPacket pack(101, (unsigned char*)&userInfo, sizeof(MUserInfo));
	 * @endcode
	 */
	CPacket(unsigned short _nCmd, unsigned char* _bData = NULL, unsigned int _nLength = 0)
	{
		nHead = 0xFEFF;  // 设置魔数包头
		nLength = (uint32_t)(sizeof(nCmd) + _nLength + sizeof(nSum));
		nCmd = _nCmd;
		sData.resize(nLength - sizeof(nCmd) - sizeof(nSum));
		memcpy((void*)sData.c_str(), _bData, _nLength);

		// 计算校验和: 对数据的每个字节求和
		nSum = 0;
		for (uint16_t i = 0; i < _nLength; i++)
			nSum += (uint16_t)(sData[i] & 0xFF);
	}

	/**
	 * @brief 解析数据包(用于接收)
	 *
	 * @param bParserAddr 待解析的原始字节数组
	 * @param len         [输入/输出] 输入为缓冲区长度,输出为实际解析的字节数
	 *                    如果解析失败,len被设为0
	 *
	 * 【解析流程】
	 * 1. 检查最小包长度是否满足
	 * 2. 扫描查找0xFEFF魔数包头
	 * 3. 读取nLength,检查完整包是否到达
	 * 4. 提取nCmd和sData
	 * 5. 验证校验和(nCmd=5截图数据除外,因数据量大跳过校验)
	 *
	 * @note 如果数据不完整(粘包/半包),len返回0,等待更多数据
	 */
	CPacket(unsigned char* bParserAddr, _IN_OUT_ int& len)
	{
		if (len == 0) return;

		// 检查最小包长度: head(2) + length(4) + cmd(2) + data(0) + sum(2) = 10字节
		if (int(sizeof(nHead) + sizeof(nLength) + sizeof(nCmd) + 0 + sizeof(nSum)) > len)
		{
			len = 0; return;  // 数据不足,等待更多数据
		}

		// 扫描查找包头魔数0xFEFF
		size_t i = 0;
		for (; (int)i < len - 1; i++)
			if (*(unsigned short*)&bParserAddr[i] == 0xFEFF) { nHead = 0xFEFF; break; }

		// 检查剩余数据是否足够包含完整的头部
		if (int(i + (sizeof(nHead) + sizeof(nLength) + sizeof(nCmd) + 0 + sizeof(nSum) - 1)) > len)
		{ len = 0; return; }

		// 跳过包头,指向nLength字段
		i += sizeof(nHead);

		// 读取数据长度
		nLength = *(unsigned int*) & bParserAddr[i];

		// 检查完整数据包是否已到达
		if (int(i + (sizeof(nLength) + nLength - 1)) > len)
		{ len = 0; return; }  // 数据不完整,等待

		// 跳过nLength,指向nCmd字段
		i += sizeof(nLength);

		// 读取命令码
		nCmd = *(unsigned short*)&bParserAddr[i];

		// 跳过nCmd,指向sData字段
		i += sizeof(nCmd);

		// 读取数据载荷
		sData.resize(nLength - sizeof(nCmd) - sizeof(nSum));
		memcpy((void*)sData.c_str(), &bParserAddr[i], sData.size());

		// 跳过sData,指向nSum字段
		i += sData.size();

		// 读取校验和
		nSum = *(unsigned short*)&bParserAddr[i];

		// 指向下一个包的起始位置
		i += sizeof(nSum);

		// 校验和验证(nCmd=5是截图数据,数据量大,跳过校验提高性能)
		if (nCmd == 5)
		{
			len = (int)i;  // 截图数据不校验,直接返回
		}
		else
		{
			// 计算实际校验和并与包内校验和比对
			unsigned short tSum = 0;
			for (size_t j = 0; j < sData.size(); j++)
				tSum += (uint16_t)(sData[j] & 0xFF);
			if (tSum == nSum)
				len = (int)i;  // 校验通过
			// 校验失败时len保持为输入值,上层需要处理
		}
	}

	/**
	 * @brief 获取序列化后的数据包(用于网络发送)
	 *
	 * @return 指向完整数据包的字节数组指针
	 *
	 * @note 返回的指针指向内部缓冲区,在下次调用Data()前有效
	 * @note 配合Size()使用: send(sock, pack.Data(), pack.Size(), 0);
	 */
	unsigned char* Data()
	{
		sOut.resize(sizeof(nHead) + sizeof(nLength) + nLength);
		unsigned char* pData = (unsigned char*)sOut.c_str();
		size_t i = 0;

		// 按顺序写入各字段
		*(unsigned short*)&pData[i] = nHead; i += sizeof(nHead);
		*(unsigned int*)& pData[i] = nLength; i += sizeof(nLength);
		*(unsigned short*)&pData[i] = nCmd; i += sizeof(nCmd);
		memcpy(&pData[i], sData.c_str(), sData.size()); i += sData.size();
		*(unsigned short*)&pData[i] = nSum; i += sizeof(nSum);

		return pData;
	}

	/**
	 * @brief 获取完整数据包的大小(字节数)
	 *
	 * @return 数据包总大小 = head(2) + length(4) + nLength
	 */
	uint16_t Size()
	{
		return (uint16_t)(sizeof(nHead) + sizeof(nLength) + nLength);
	}

	/**
	 * @brief 赋值运算符重载,实现深拷贝
	 */
	CPacket& operator=(const CPacket& _pack)
	{
		nHead = _pack.nHead;
		nLength = _pack.nLength;
		nCmd = _pack.nCmd;
		sData.resize(_pack.sData.size());
		memcpy((void*)sData.c_str(), _pack.sData.c_str(), _pack.sData.length());
		nSum = _pack.nSum;
		return *this;
	}

	/**
	 * @brief 转换为可读字符串(调试用,多行格式)
	 */
	std::string ToString()
	{
		std::string info;
		char chInfo[0xff]{};
		sprintf(chInfo, "%snHead    : %d\r\n", chInfo, nHead);
		sprintf(chInfo, "%snLength  : %d\r\n", chInfo, nLength);
		sprintf(chInfo, "%ssDataLen : %d\r\n", chInfo, sData.size());
		sprintf(chInfo, "%snCmd     : %d\r\n", chInfo, nCmd);
		sprintf(chInfo, "%snSum     : %d\r\n", chInfo, nSum);
		info = chInfo;
		return info;
	}

	/**
	 * @brief 转换为可读字符串(调试用,单行格式)
	 */
	std::string ToString2()
	{
		std::string info;
		char chInfo[0xff]{};
		sprintf(chInfo, "%snHead : %d ", chInfo, nHead);
		sprintf(chInfo, "%snLength : %d ", chInfo, nLength);
		sprintf(chInfo, "%ssDataLen : %d ", chInfo, sData.size());
		sprintf(chInfo, "%snCmd : %d ", chInfo, nCmd);
		sprintf(chInfo, "%snSum : %d ", chInfo, nSum);
		info = chInfo;
		return info;
	}
};

/**
 * @struct MUserInfo
 * @brief 用户信息结构体 - 存储每个在线客户端的网络信息
 *
 * 【在UDP穿透中的作用】
 * 此结构体是UDP穿透的核心数据结构,中继服务器用它来:
 * 1. 记录每个客户端的公网IP和端口(NAT映射后的地址)
 * 2. 在客户端请求P2P连接时,将对方的MUserInfo发送过去
 * 3. 客户端收到对方的MUserInfo后,向该地址发送UDP打洞包
 *
 * 【为什么需要记录公网地址】
 * 客户端自己只知道内网地址(如192.168.1.100:12345),
 * 但经过NAT后,中继服务器看到的是公网地址(如203.0.113.50:54321)。
 * 穿透时必须使用这个公网地址,否则数据包无法到达对方。
 */
struct MUserInfo
{
	/**
	 * @brief TCP套接字描述符
	 * @note 中继服务器用于向该客户端发送TCP消息
	 */
	int tcpSock;

	/**
	 * @brief 用户唯一标识ID
	 * @note 通常使用时间戳生成,用于区分不同的客户端
	 * @note 客户端请求连接时,通过此ID指定目标用户
	 */
	unsigned long long id;

	/**
	 * @brief 客户端的公网IP地址(字符串格式,如"203.0.113.50")
	 * @note 这是经过NAT转换后的地址,由中继服务器从UDP包的源地址获取
	 * @note UDP打洞时,对方需要向这个IP发送数据包
	 */
	char ip[16];

	/**
	 * @brief 客户端的公网端口号
	 * @note 这是经过NAT映射后的端口,与客户端本地绑定的端口可能不同
	 * @note UDP打洞时,对方需要向这个端口发送数据包
	 */
	short port;

	/**
	 * @brief 最后一次收到心跳包的时间戳(毫秒)
	 * @note 用于检测客户端是否在线
	 * @note 如果超过5秒没有心跳,认为客户端离线
	 */
	long long last;

	/**
	 * @brief 构造函数
	 *
	 * @param _ip   IP地址字符串
	 * @param _port 端口号
	 */
	MUserInfo(const char* _ip, const short _port)
	{
		memcpy(ip, _ip, sizeof(ip));
		port = _port;
	}
};

/**
 * @struct ConnectIds
 * @brief P2P连接请求结构体 - 用于请求两个客户端互相连接
 *
 * 【使用场景】
 * 当控制端(Client)想要连接被控端(Server)时:
 * 1. 控制端发送命令104,携带ConnectIds{自己的ID, 目标的ID}
 * 2. 中继服务器收到后,找到两个客户端的MUserInfo
 * 3. 中继服务器向双方分别发送对方的公网地址(命令105)
 * 4. 双方开始互相发送UDP打洞包
 */
struct ConnectIds
{
	/**
	 * @brief 发起连接请求的客户端ID(通常是控制端)
	 */
	unsigned long long id0;

	/**
	 * @brief 目标客户端ID(通常是被控端)
	 */
	unsigned long long id1;
};

#pragma pack(pop)

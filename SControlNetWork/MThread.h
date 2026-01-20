/**
 * @file MThread.h
 * @brief 线程池实现 - 用于并发处理UDP穿透中的多客户端连接
 *
 * ============================================================================
 *                            线程池在UDP穿透中的作用
 * ============================================================================
 *
 * 【为什么需要线程池】
 * UDP穿透中继服务器需要同时处理:
 * 1. 多个客户端的TCP连接(控制通道)
 * 2. 多个客户端的UDP数据包(穿透通道)
 * 3. 心跳检测、在线状态维护等后台任务
 *
 * 使用线程池可以:
 * - 复用线程,避免频繁创建/销毁线程的开销
 * - 限制并发数,防止系统资源耗尽
 * - 将任务分配给空闲线程执行
 *
 * 【线程池结构】
 *
 *    ┌─────────────────────────────────────────────────────────┐
 *    │                    CMThreadPool                         │
 *    │  ┌──────────┬──────────┬──────────┬──────────┐         │
 *    │  │ CMThread │ CMThread │ CMThread │   ...    │         │
 *    │  │  (空闲)  │ (工作中)  │  (空闲)  │          │         │
 *    │  └──────────┴──────────┴──────────┴──────────┘         │
 *    └─────────────────────────────────────────────────────────┘
 *                            ↑
 *                   DispatchWork(CMWork)
 *                            │
 *    ┌─────────────────────────────────────────────────────────┐
 *    │  任务队列: ThreadTcpProc, ThreadUdpProc, ThreadTcpClnt │
 *    └─────────────────────────────────────────────────────────┘
 *
 * ============================================================================
 */

#pragma once

#include <pthread.h>
#include <atomic>
#include <vector>
#include <mutex>
#include <unistd.h>

/**
 * @class CMFuncBase
 * @brief 成员函数指针的基类
 *
 * 所有需要使用线程池的类都应继承此基类。
 * 这是C++实现成员函数回调的一种技巧。
 *
 * @note UDPPassNetWork、UDPPassServer、UDPPassClient都继承此类
 */
class CMFuncBase {};

/**
 * @typedef MT_FUNC
 * @brief 无参数成员函数指针类型
 *
 * 指向形如 int ClassName::FuncName() 的成员函数
 *
 * @example
 * @code
 *     MT_FUNC func = (MT_FUNC)&UDPPassNetWork::ThreadUdpProc;
 * @endcode
 */
typedef int (CMFuncBase::* MT_FUNC)();

/**
 * @typedef MT_FUNC2
 * @brief 带void*参数的成员函数指针类型
 *
 * 指向形如 int ClassName::FuncName(void* arg) 的成员函数
 * 用于需要传递参数给线程的场景
 *
 * @example
 * @code
 *     MT_FUNC2 func = (MT_FUNC2)&UDPPassNetWork::ThreadTcpClnt;
 *     // ThreadTcpClnt(void* arg) 中 arg 可以是客户端socket
 * @endcode
 */
typedef int (CMFuncBase::* MT_FUNC2)(void* arg);


/**
 * @class CMWork
 * @brief 工作任务封装类 - 封装要在线程中执行的成员函数
 *
 * 【设计说明】
 * CMWork将"对象指针 + 成员函数指针 + 参数"打包成一个可调用对象。
 * 线程池中的线程通过调用 CMWork() 来执行实际的工作函数。
 *
 * 【使用示例】
 * @code
 *     // 创建一个执行ThreadUdpProc的任务
 *     CMWork work(this, (MT_FUNC)&UDPPassNetWork::ThreadUdpProc);
 *
 *     // 创建一个带参数的任务(处理特定客户端)
 *     int clientSock = accept(...);
 *     CMWork work(this, (MT_FUNC2)&UDPPassNetWork::ThreadTcpClnt,
 *                 reinterpret_cast<void*>(clientSock));
 * @endcode
 */
class CMWork
{
public:
	/**
	 * @brief 执行成员函数的对象指针(this指针)
	 */
	CMFuncBase* thiz;

	/**
	 * @brief 无参数成员函数指针
	 */
	MT_FUNC     func;

	/**
	 * @brief 带参数成员函数指针
	 */
	MT_FUNC2    func2;

	/**
	 * @brief 传递给func2的参数
	 * @note 常用于传递客户端socket描述符
	 */
	void*		arg;

	/**
	 * @brief 构造无参数任务
	 *
	 * @param objThis 执行成员函数的对象指针
	 * @param objFunc 要执行的成员函数指针
	 *
	 * @example
	 * @code
	 *     CMWork work(this, (MT_FUNC)&UDPPassNetWork::ThreadUdpProc);
	 * @endcode
	 */
	CMWork(CMFuncBase* objThis, MT_FUNC objFunc) : func(nullptr), func2(nullptr)
	{
		thiz = objThis;
		func = objFunc;
	}

	/**
	 * @brief 构造带参数任务
	 *
	 * @param objThis 执行成员函数的对象指针
	 * @param objFunc 要执行的成员函数指针
	 * @param _arg    传递给函数的参数(如客户端socket)
	 *
	 * @example
	 * @code
	 *     int clntSock = accept(m_tcpSock, ...);
	 *     CMWork work(this, (MT_FUNC2)&UDPPassNetWork::ThreadTcpClnt,
	 *                 reinterpret_cast<void*>(clntSock));
	 * @endcode
	 */
	CMWork(CMFuncBase* objThis, MT_FUNC2 objFunc, void* _arg = nullptr) : func(nullptr), func2(nullptr)
	{
		thiz = objThis;
		func2 = objFunc;
		arg = _arg;
	}

	/**
	 * @brief 函数调用运算符重载 - 执行封装的成员函数
	 *
	 * @return 成员函数的返回值
	 *         - 返回0: 任务完成,保持工作状态(循环任务)
	 *         - 返回非0: 任务结束,线程变为空闲
	 *
	 * @note 通过 (thiz->*func)() 语法调用成员函数
	 */
	int operator()()
	{
		if(func)
		{
			return (thiz->*func)();
		}
		if (func2)
		{
			return (thiz->*func2)(arg);
		}
		return -1;
	}
};


/**
 * @class CMThread
 * @brief 工作线程类 - 线程池中的单个工作线程
 *
 * 【工作流程】
 *
 *    Start()
 *       │
 *       ↓
 *   ThreadEntry()     ←─────────────────┐
 *       │                               │
 *       ↓                               │
 *   ThreadMain()                        │
 *       │                               │
 *       ↓                               │
 *   while(m_run)      ←───────────┐     │
 *       │                         │     │
 *       ↓                         │     │
 *   m_work == NULL?               │     │
 *       │                         │     │
 *    是 │ 否                      │     │
 *       ↓                         │     │
 *   usleep(10ms)    (*m_work)()   │     │
 *       │                │        │     │
 *       └────────────────┼────────┘     │
 *                        │              │
 *                   返回非0?            │
 *                        │              │
 *                     是 │ 否           │
 *                        ↓              │
 *                   delete m_work       │
 *                   m_work = NULL ──────┘
 */
class CMThread
{
private:
	/**
	 * @brief 当前工作任务(原子指针,线程安全)
	 * @note NULL表示线程空闲,非NULL表示正在执行任务
	 */
	std::atomic<CMWork*> m_work;

	/**
	 * @brief POSIX线程句柄
	 */
	pthread_t            m_thread;

	/**
	 * @brief 线程运行标志
	 * @note true=运行中, false=停止
	 */
	bool				 m_run;

	/**
	 * @brief 线程入口函数(静态函数,作为pthread_create的参数)
	 *
	 * @param arg CMThread对象指针
	 * @return NULL
	 *
	 * @note pthread要求入口函数是静态的或全局的
	 * @note 通过arg参数传入this指针,再调用成员函数ThreadMain
	 */
	static void* ThreadEntry(void* arg)
	{
		CMThread* thiz = (CMThread*)arg;
		thiz->ThreadMain();
		pthread_detach(pthread_self());  // 分离线程,结束后自动回收资源
		pthread_exit(0);
	}

	/**
	 * @brief 线程主循环
	 *
	 * 【循环逻辑】
	 * 1. 检查是否有工作任务(m_work)
	 * 2. 如果没有,休眠10ms后重试
	 * 3. 如果有,执行任务并检查返回值
	 * 4. 返回非0表示任务完成,清理并等待下一个任务
	 */
	void ThreadMain()
	{
		while (m_run)
		{
			// 等待任务分配
			while (m_work == NULL)
			{
				usleep(10000);  // 休眠10ms,避免CPU空转
			}

			// 执行任务
			int ret = (*m_work)();

			// 检查任务是否完成
			if (ret != 0)
			{
				delete m_work;   // 释放任务对象
				m_work = NULL;   // 标记为空闲
			}
			// ret == 0 表示任务需要继续执行(如循环监听)
		}
	}

public:
	/**
	 * @brief 构造函数 - 初始化线程状态
	 */
	CMThread()
	{
		m_work = NULL;
		m_thread = -1;
		m_run = true;
	}

	/**
	 * @brief 析构函数 - 停止线程
	 */
	~CMThread()
	{
		Stop();
	}

	/**
	 * @brief 分配工作任务给此线程
	 *
	 * @param work 要执行的工作任务
	 *
	 * @note 如果已有任务会被替换(先delete旧任务)
	 * @note 调用前应先用IsFree()检查线程是否空闲
	 */
	void Work(const CMWork& work)
	{
		if (m_work != NULL)
		{
			delete m_work;
		}
		m_work = new CMWork(work);
	}

	/**
	 * @brief 启动线程
	 *
	 * @return true=启动成功, false=启动失败
	 */
	bool Start()
	{
		pthread_create(&m_thread, NULL, ThreadEntry, this);
		if (m_thread == 0)
		{
			printf("线程创建失败\r\n");
			return false;
		}
		return true;
	}

	/**
	 * @brief 停止线程
	 *
	 * @return true=停止成功, false=停止失败
	 *
	 * @note 设置m_run=false后等待线程退出
	 */
	bool Stop()
	{
		if (m_run == false)
		{
			return true;  // 已经停止
		}
		m_run = false;
		void* thret;
		int ret = pthread_join(m_thread, &thret);  // 等待线程结束
		if (ret == 0)
		{
			return true;
		}
		return false;
	}

	/**
	 * @brief 检查线程是否空闲(可接受新任务)
	 *
	 * @return true=空闲, false=忙碌或已停止
	 *
	 * @note 线程池通过此方法找到空闲线程分配任务
	 */
	bool IsFree()
	{
		if (m_run && (m_work == NULL))
		{
			return true;
		}
		return false;
	}
};


/**
 * @class CMThreadPool
 * @brief 线程池类 - 管理多个工作线程
 *
 * 【使用方式】
 * @code
 *     // 1. 创建线程池(10个工作线程)
 *     CMThreadPool pool(10);
 *
 *     // 2. 分配任务
 *     pool.DispatchWork(CMWork(this, (MT_FUNC)&MyClass::TaskFunc));
 *
 *     // 3. 启动所有线程
 *     pool.Invoke();
 *
 *     // 4. 程序结束时自动停止(析构函数调用Stop)
 * @endcode
 *
 * 【在UDP穿透中的应用】
 * @code
 *     m_thpool(10);  // 创建10个工作线程
 *
 *     // 分配UDP监听任务
 *     m_thpool.DispatchWork(CMWork(this, (MT_FUNC)&UDPPassNetWork::ThreadUdpProc));
 *
 *     // 分配TCP监听任务
 *     m_thpool.DispatchWork(CMWork(this, (MT_FUNC)&UDPPassNetWork::ThreadTcpProc));
 *
 *     // 启动线程池
 *     m_thpool.Invoke();
 * @endcode
 */
class CMThreadPool
{
private:
	/**
	 * @brief 工作线程数组
	 */
	std::vector<CMThread*>	m_vecThreads;

	/**
	 * @brief 互斥锁,保护线程数组的并发访问
	 */
	std::mutex				m_mutex;

public:
	/**
	 * @brief 构造函数 - 创建指定数量的工作线程
	 *
	 * @param count 线程数量
	 *
	 * @note 线程创建后处于空闲状态,需调用Invoke()启动
	 */
	CMThreadPool(int count)
	{
		m_mutex.lock();
		for (int i = 0; i < count; i++)
		{
			m_vecThreads.push_back(new CMThread());
		}
		m_mutex.unlock();
	}

	/**
	 * @brief 析构函数 - 停止并销毁所有线程
	 */
	~CMThreadPool()
	{
		Stop();
		for (size_t i = 0; i < m_vecThreads.size(); i++)
		{
			delete m_vecThreads.at(i);
		}
		m_mutex.lock();
		m_vecThreads.clear();
		m_mutex.unlock();
	}

	/**
	 * @brief 启动所有工作线程
	 *
	 * @return true=全部启动成功, false=有线程启动失败
	 *
	 * @note 如果有线程启动失败,会停止所有已启动的线程
	 */
	bool Invoke()
	{
		bool isOk = true;
		for (size_t i = 0; i < m_vecThreads.size(); i++)
		{
			if (!m_vecThreads.at(i)->Start())
			{
				isOk = false;
				break;
			}
		}
		if (isOk)
		{
			return true;
		}
		// 启动失败,停止所有线程
		for (size_t i = 0; i < m_vecThreads.size(); i++)
		{
			m_vecThreads.at(i)->Stop();
		}
		return false;
	}

	/**
	 * @brief 停止所有工作线程
	 *
	 * @return true=全部停止成功, false=有线程停止失败
	 */
	bool Stop()
	{
		bool isOk = true;
		for (size_t i = 0; i < m_vecThreads.size(); i++)
		{
			if (!m_vecThreads.at(i)->Stop())
			{
				isOk = false;
				break;
			}
		}
		if (isOk == false)
		{
			printf("线程关闭失败");
		}
		return isOk;
	}

	/**
	 * @brief 分配任务到空闲线程
	 *
	 * @param work 要执行的任务
	 *
	 * 【分配策略】
	 * 遍历线程池,找到第一个空闲线程并分配任务。
	 * 如果所有线程都忙碌,任务会被丢弃(需要调用者处理)。
	 *
	 * @note 实际使用中应确保有足够的线程处理并发任务
	 */
	void DispatchWork(const CMWork& work)
	{
		for (size_t i = 0; i < m_vecThreads.size(); i++)
		{
			if (m_vecThreads.at(i)->IsFree())
			{
				m_vecThreads.at(i)->Work(work);
				break;
			}
		}
	}
};

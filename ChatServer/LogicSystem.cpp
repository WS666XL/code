#include "LogicSystem.h"
#include "Logger.h"
#include "StatusGrpcClient.h"
#include "MysqlMgr.h"
#include "const.h"
#include "RedisMgr.h"
#include"UserMgr.h"
#include"ChatGrpcClient.h"
#include"CServer.h"
#include"utils.h"
#include <algorithm>
using namespace std;

LogicSystem::LogicSystem():_b_stop(false), _p_server(nullptr){
	RegisterCallBacks();
	const std::size_t worker_count = std::max<std::size_t>(4, std::thread::hardware_concurrency());
	_shards.reserve(worker_count);
	for (std::size_t i = 0; i < worker_count; ++i) {
		_shards.push_back(std::make_unique<WorkerShard>());
	}
	for (std::size_t i = 0; i < worker_count; ++i) {
		_shards[i]->worker_thread = std::thread(&LogicSystem::DealMsg, this, i);
	}
	LLOG_INFO << "LogicSystem started with " << worker_count << " sharded worker threads";
}

// main 里把 CServer 智能指针传进来，踢人时用它清除旧 session
void LogicSystem::SetServer(std::shared_ptr<CServer> pserver) {
	_p_server = pserver;
}

LogicSystem::~LogicSystem(){
	for (auto& shard : _shards) {
		std::lock_guard<std::mutex> lk(shard->mutex);
		_b_stop = true;
		shard->consume.notify_one();
	}
	for (auto& shard : _shards) {
		if (shard->worker_thread.joinable()) {
			shard->worker_thread.join();
		}
	}
}

void LogicSystem::PostMsgToQue(shared_ptr <LogicNode> msg) {
	// 按 session_id 哈希路由到固定分片：单连接内消息严格保序，多连接跨分片并行
	std::size_t shard_idx = 0;
	if (msg && msg->_session) {
		shard_idx = std::hash<std::string>{}(msg->_session->GetSessionId()) % _shards.size();
	}
	auto& shard = *_shards[shard_idx];
	std::unique_lock<std::mutex> unique_lk(shard.mutex);
	shard.msg_que.push(msg);
	//由0变为1则发送通知信号
	if (shard.msg_que.size() == 1) {
		unique_lk.unlock();
		shard.consume.notify_one();
	}
}

void LogicSystem::DealMsg(std::size_t shard_idx) {
	auto& shard = *_shards[shard_idx];
	for (;;) {
		std::unique_lock<std::mutex> unique_lk(shard.mutex);
		//判断队列为空则用条件变量阻塞等待，并释放锁
		while (shard.msg_que.empty() && !_b_stop) {
			shard.consume.wait(unique_lk);
		}

		//判断是否为关闭状态，把剩余队列整体换出后解锁再执行，避免持锁执行业务
		if (_b_stop ) {
			std::queue<shared_ptr<LogicNode>> pending;
			pending.swap(shard.msg_que);
			unique_lk.unlock();
			while (!pending.empty()) {
				auto msg_node = pending.front();
				pending.pop();
				LLOG_DEBUG << "recv_msg id  is " << msg_node->_recvnode->_msg_id << endl;
				auto call_back_iter = _fun_callbacks.find(msg_node->_recvnode->_msg_id);
				if (call_back_iter == _fun_callbacks.end()) {
					continue;
				}
				call_back_iter->second(msg_node->_session, msg_node->_recvnode->_msg_id,
					std::string(msg_node->_recvnode->_data, msg_node->_recvnode->_total_len));//改成_total_len
			}
			break;
		}

		//如果没有停服，且说明队列中有数据：取出并弹出后立刻解锁，避免持锁执行同步 I/O 阻塞 IO 线程入队
		auto msg_node = shard.msg_que.front();
		shard.msg_que.pop();
		unique_lk.unlock();

		LLOG_DEBUG << "recv_msg id  is " << msg_node->_recvnode->_msg_id << endl;
		auto call_back_iter = _fun_callbacks.find(msg_node->_recvnode->_msg_id);
		if (call_back_iter == _fun_callbacks.end()) {
			LLOG_WARN << "msg id [" << msg_node->_recvnode->_msg_id << "] handler not found" << std::endl;
			continue;
		}
		call_back_iter->second(msg_node->_session, msg_node->_recvnode->_msg_id, 
			std::string(msg_node->_recvnode->_data, msg_node->_recvnode->_total_len));//改成_total_len
	}
}

void LogicSystem::RegisterCallBacks() {
	_fun_callbacks[MSG_CHAT_LOGIN] = std::bind(&LogicSystem::LoginHandler, this,
		placeholders::_1, placeholders::_2, placeholders::_3);
	_fun_callbacks[ID_SEARCH_USER_REQ] = std::bind(&LogicSystem::SearchInfo, this,
		placeholders::_1, placeholders::_2, placeholders::_3);
	_fun_callbacks[ID_ADD_FRIEND_REQ] = std::bind(&LogicSystem::AddFriendApply, this,
		placeholders::_1, placeholders::_2, placeholders::_3);
	_fun_callbacks[ID_AUTH_FRIEND_REQ] = std::bind(&LogicSystem::AuthFriendApply, this,
		placeholders::_1, placeholders::_2, placeholders::_3);
	_fun_callbacks[ID_TEXT_CHAT_MSG_REQ] = std::bind(&LogicSystem::DealChatTextMsg, this,
		placeholders::_1, placeholders::_2, placeholders::_3);
	_fun_callbacks[ID_HEART_BEAT_REQ] = std::bind(&LogicSystem::HeartBeatHandler, this,
		placeholders::_1, placeholders::_2, placeholders::_3);
	_fun_callbacks[ID_LOAD_CHAT_THREAD_REQ] = std::bind(&LogicSystem::GetUserThreadsHandler, this,
		placeholders::_1, placeholders::_2, placeholders::_3);
	_fun_callbacks[ID_CREATE_PRIVATE_CHAT_REQ] = std::bind(&LogicSystem::CreatePrivateChat, this,
		placeholders::_1, placeholders::_2, placeholders::_3);
	_fun_callbacks[ID_LOAD_CHAT_MSG_REQ] = std::bind(&LogicSystem::LoadChatMsg, this,
		placeholders::_1, placeholders::_2, placeholders::_3);
	_fun_callbacks[ID_CREATE_GROUP_REQ] = std::bind(&LogicSystem::DealCreateGroup, this,
		placeholders::_1, placeholders::_2, placeholders::_3);
	// 1035 图片/文件聊天消息：先入库拿 message_id 回 1036，
	// 客户端拿到 message_id 后才发 1037 把文件传到资源服务器。
	// 少了这个注册，客户端会一直等 1036，图片气泡卡在 0% 且收方收不到任何消息
	_fun_callbacks[ID_IMG_CHAT_MSG_REQ] = std::bind(&LogicSystem::DealChatImgMsg, this,
		placeholders::_1, placeholders::_2, placeholders::_3);
	// 1061 删除单条消息：只给当前用户写删除标记，对方记录不变
	_fun_callbacks[ID_DELETE_CHAT_MSG_REQ] = std::bind(&LogicSystem::DeleteChatMsg, this,
		placeholders::_1, placeholders::_2, placeholders::_3);
	// 1020 修改个人资料
	_fun_callbacks[ID_UPDATE_USER_INFO_REQ] = std::bind(&LogicSystem::UpdateUserInfo, this,
		placeholders::_1, placeholders::_2, placeholders::_3);
	// 1063 好友备注 / 1065 双向删除好友
	_fun_callbacks[ID_SET_FRIEND_REMARK_REQ] = std::bind(&LogicSystem::SetFriendRemark, this,
		placeholders::_1, placeholders::_2, placeholders::_3);
	_fun_callbacks[ID_DELETE_FRIEND_REQ] = std::bind(&LogicSystem::DeleteFriend, this,
		placeholders::_1, placeholders::_2, placeholders::_3);
	// 1068 拉群成员 / 1070 群主踢人 / 1073 群主解散群聊 / 1077 非群主退出群聊
	_fun_callbacks[ID_GET_GROUP_MEMBERS_REQ] = std::bind(&LogicSystem::GetGroupMembersHandler, this,
		placeholders::_1, placeholders::_2, placeholders::_3);
	_fun_callbacks[ID_KICK_GROUP_MEMBER_REQ] = std::bind(&LogicSystem::KickGroupMemberHandler, this,
		placeholders::_1, placeholders::_2, placeholders::_3);
	_fun_callbacks[ID_DISSOLVE_GROUP_REQ] = std::bind(&LogicSystem::DissolveGroupHandler, this,
		placeholders::_1, placeholders::_2, placeholders::_3);
	_fun_callbacks[ID_QUIT_GROUP_REQ] = std::bind(&LogicSystem::QuitGroupHandler, this,
		placeholders::_1, placeholders::_2, placeholders::_3);
}
bool LogicSystem::GetBaseInfo(std::string base_key, int uid, std::shared_ptr<UserInfo>& userinfo)
{
	//优先查redis中查询用户信息
	std::string info_str = "";
	bool b_base = RedisMgr::GetInstance()->Get(base_key, info_str);
	if (b_base) {
		Json::Reader reader;
		Json::Value root;
		reader.parse(info_str, root);
		userinfo->uid = root["uid"].asInt();
		userinfo->name = root["name"].asString();
		userinfo->pwd = root["pwd"].asString();
		userinfo->email = root["email"].asString();
		userinfo->nick = root["nick"].asString();
		userinfo->desc = root["desc"].asString();
		userinfo->sex = root["sex"].asInt();
		userinfo->icon = root["icon"].asString();
		LLOG_DEBUG << "user login uid is " << userinfo->uid << " name is "
			<< userinfo->name << " email is " << userinfo->email << endl;
	}
	else {
		//redis中没有则查询mysql
		//查询数据库
		std::shared_ptr<UserInfo> user_info = nullptr;
		user_info = MysqlMgr::GetInstance()->GetUser(uid);
		if (user_info == nullptr) {
			return false;
		}

		userinfo = user_info;

		//将数据库内容写入redis缓存
		Json::Value redis_root;
		redis_root["uid"] = uid;
		redis_root["pwd"] = userinfo->pwd;
		redis_root["name"] = userinfo->name;
		redis_root["email"] = userinfo->email;
		redis_root["nick"] = userinfo->nick;
		redis_root["desc"] = userinfo->desc;
		redis_root["sex"] = userinfo->sex;
		redis_root["icon"] = userinfo->icon;
		RedisMgr::GetInstance()->Set(base_key, redis_root.toStyledString());
	}
	return true;
}

bool LogicSystem::isPureDigit(const std::string& str)
{
	for (char c : str) {
		if (!std::isdigit(c)) {
			return false;
		}
	}
	return true;
}

void LogicSystem::LoginHandler(shared_ptr<CSession> session, const short &msg_id, const string &msg_data) {
	Json::Reader reader;
	Json::Value root;
	reader.parse(msg_data, root);
	auto uid = root["uid"].asInt();
	auto token = root["token"].asString();
	LLOG_INFO << "user login uid is  " << uid << " user token  is "<<
		token<< endl;
	//从状态服务器获取token匹配是否准确
	/*auto rsp = StatusGrpcClient::GetInstance()->Login(uid, root["token"].asString());
	Json::Value  rtvalue;
	Defer defer([this, &rtvalue, session]() {
		std::string return_str = rtvalue.toStyledString();
		session->Send(return_str, MSG_CHAT_LOGIN_RSP);
	});*/
	Json::Value  rtvalue;
	Defer defer([this, &rtvalue, session]() {
		std::string return_str = rtvalue.toStyledString();
		session->Send(return_str, MSG_CHAT_LOGIN_RSP);
		});

	//从redis获取用户token是否正确
	std::string uid_str = std::to_string(uid);
	std::string token_key = USERTOKENPREFIX + uid_str;
	std::string token_value = "";
	bool success = RedisMgr::GetInstance()->Get(token_key, token_value);
	if (!success) {
		rtvalue["error"] = ErrorCodes::UidInvalid;
		return;
	}
	if (token_value != token) {
		rtvalue["error"] = ErrorCodes::TokenInvalid;
		return;
	}
	rtvalue["error"] = ErrorCodes::Success;
	/*rtvalue["error"] = rsp.error();
	if (rsp.error() != ErrorCodes::Success) {
		return;
	}*/

	std::string base_key = USER_BASE_INFO + uid_str;
	auto user_info = std::make_shared<UserInfo>();
	bool b_base = GetBaseInfo(base_key, uid, user_info);
	if (!b_base) {
		rtvalue["error"] = ErrorCodes::UidInvalid;
		return;
	}
	rtvalue["uid"] = uid;
	rtvalue["pwd"] = user_info->pwd;
	rtvalue["name"] = user_info->name;
	rtvalue["email"] = user_info->email;
	rtvalue["nick"] = user_info->nick;
	rtvalue["desc"] = user_info->desc;
	rtvalue["sex"] = user_info->sex;
	rtvalue["icon"] = user_info->icon;
	//回包带 token：客户端 1006 handler 会 SetToken 存起来，
	//头像上传（1031 首块）/图片上传（1037）都靠它做服务端鉴权——
	//此前回包漏带该字段，客户端用空串覆盖了 HTTP 登录阶段存的有效 token，
	//导致上传首块永远被 TokenInvalid 拒收（对齐老师版原实现）
	rtvalue["token"] = token;
	//从数据库获取申请列表
	std::vector<std::shared_ptr<ApplyInfo>> apply_list;
	auto b_apply = GetFriendApplyInfo(uid, apply_list);
	if (b_apply) {
		for (auto& apply : apply_list) {
			Json::Value obj;
			obj["name"] = apply->_name;
			obj["uid"] = apply->_uid;
			obj["icon"] = apply->_icon;
			obj["nick"] = apply->_nick;
			obj["sex"] = apply->_sex;
			obj["desc"] = apply->_desc;
			obj["status"] = apply->_status;
			rtvalue["apply_list"].append(obj);
		}
	}

	//获取好友列表
	// 每个用户都固定拥有 AI 助手好友（幂等，重复登录不会重复插入）
	MysqlMgr::GetInstance()->EnsureFriend(uid, AI_BOT_UID);

	std::vector<std::shared_ptr<UserInfo>> friend_list;
	bool b_friend_list = GetFriendList(uid, friend_list);
	for (auto& friend_ele : friend_list) {
		Json::Value obj;
		obj["name"] = friend_ele->name;
		obj["uid"] = friend_ele->uid;
		obj["icon"] = friend_ele->icon;
		obj["nick"] = friend_ele->nick;
		obj["sex"] = friend_ele->sex;
		obj["desc"] = friend_ele->desc;
		obj["back"] = friend_ele->back;
		rtvalue["friend_list"].append(obj);
	}


	auto server_name = ConfigMgr::Inst().GetValue("SelfServer", "Name");
	//将登录数量增加
	auto rd_res = RedisMgr::GetInstance()->HGet(LOGIN_COUNT, server_name);
	int count = 0;
	if (!rd_res.empty()) {
		count = std::stoi(rd_res);
	}

	count++;
	auto count_str = std::to_string(count);
	RedisMgr::GetInstance()->HSet(LOGIN_COUNT, server_name, count_str);

	//此处添加分布式锁，让"查旧登录→踢人→写新登录"这段流程独占执行，
	//防止两个节点同时给同一 uid 登录时互相漏踢
	{
		//拼接用户 uid 对应的锁 key
		auto lock_key = LOCK_PREFIX + uid_str;
		auto identifier = RedisMgr::GetInstance()->acquireLock(lock_key, LOCK_TIME_OUT, ACQUIRE_TIME_OUT);
		//利用defer解锁
		Defer defer2([this, identifier, lock_key]() {
			RedisMgr::GetInstance()->releaseLock(lock_key, identifier);
			});

		//查 Redis 里该 uid 上次登录记录的节点名（uip_1001 -> "chatserver1"）
		std::string uid_ip_value = "";
		auto uid_ip_key = USERIPPREFIX + uid_str;
		bool b_ip = RedisMgr::GetInstance()->Get(uid_ip_key, uid_ip_value);
		LLOG_INFO << "kick check: GET " << uid_ip_key << " -> [" << uid_ip_value
			<< "]  self=" << server_name << std::endl;
		//说明用户已经登录了，此处应该踢掉之前的用户登录状态
		if (b_ip) {
			//获取当前服务器名字
			auto& cfg = ConfigMgr::Inst();
			auto self_name = cfg["SelfServer"]["Name"];
			//如果之前登录的节点和当前相同，则直接在本服务器踢掉旧连接
			if (uid_ip_value == self_name) {
				LLOG_INFO << "kick: same server, clearing local old session" << std::endl;
				//查找旧有的连接
				auto old_session = UserMgr::GetInstance()->GetSession(uid);

				//此处应该发送踢人消息
				if (old_session) {
					old_session->NotifyOffline(uid);
					//清除旧的连接
					_p_server->ClearSession(old_session->GetSessionId());
					LLOG_INFO << "kick: local old session kicked" << std::endl;
				}

			}
			else {
				//如果之前登录在另一台节点，则通过 gRPC 通知那台节点踢掉
				LLOG_INFO << "kick: cross server, notifying [" << uid_ip_value << "]" << std::endl;
				KickUserReq kick_req;
				kick_req.set_uid(uid);
				ChatGrpcClient::GetInstance()->NotifyKickUser(uid_ip_value, kick_req);
			}
		}

		//session绑定用户uid
		session->SetUserId(uid);
		//为用户设置登录的节点名字（下次登录靠这个判断"旧登录在哪台节点"）
		std::string  ipkey = USERIPPREFIX + uid_str;
		RedisMgr::GetInstance()->Set(ipkey, server_name);
		//uid和session绑定管理,方便以后踢人操作
		UserMgr::GetInstance()->SetUserSession(uid, session);
		//记录 uid 当前绑定的 session id
		std::string  uid_session_key = USER_SESSION_PREFIX + uid_str;
		RedisMgr::GetInstance()->Set(uid_session_key, session->GetSessionId());
	}

	return;
}

// 心跳：客户端每 10s 发一次 {fromuid:xx}，回 error=0 即可
void LogicSystem::HeartBeatHandler(std::shared_ptr<CSession> session, const short& msg_id, const string& msg_data) {
	Json::Reader reader;
	Json::Value root;
	reader.parse(msg_data, root);
	auto uid = root["fromuid"].asInt();
	LLOG_DEBUG << "receive heart beat msg, uid is " << uid << std::endl;
	Json::Value  rtvalue;
	rtvalue["error"] = ErrorCodes::Success;
	session->Send(rtvalue.toStyledString(), ID_HEARTBEAT_RSP);
}

// 加载聊天线程列表：请求 {uid, thread_id(上页最后一条，首页传0)}，
// 回 {error, uid, load_more, next_last_id, threads:[{thread_id,type,user1_id,user2_id}]}
void LogicSystem::GetUserThreadsHandler(std::shared_ptr<CSession> session,
	const short& msg_id, const string& msg_data)
{
	//从数据库加载 chat_thread 记录
	Json::Reader reader;
	Json::Value root;
	reader.parse(msg_data, root);
	auto uid = root["uid"].asInt();
	int last_id = root["thread_id"].asInt();
	LLOG_INFO << "get uid  threads  " << uid << std::endl;

	Json::Value  rtvalue;
	rtvalue["error"] = ErrorCodes::Success;
	rtvalue["uid"] = uid;
	Defer defer([this, &rtvalue, session]() {
		std::string return_str = rtvalue.toStyledString();
		session->Send(return_str, ID_LOAD_CHAT_THREAD_RSP);
		});

	std::vector<std::shared_ptr<ChatThreadInfo>> threads;

	int page_size = 10;
	bool load_more = false;
	int next_last_id = 0;
	bool res = GetUserThreads(uid, last_id, page_size, threads, load_more, next_last_id);
	if (!res) {
		rtvalue["error"] = ErrorCodes::UidInvalid;
		return;
	}

	rtvalue["load_more"] = load_more;
	rtvalue["next_last_id"] = (int)next_last_id;
	//整理 threads 数据写入 json 返回
	for (auto& thread : threads) {
		Json::Value thread_value;
		thread_value["thread_id"] = int(thread->_thread_id);
		thread_value["type"] = thread->_type;
		thread_value["user1_id"] = thread->_user1_id;
		thread_value["user2_id"] = thread->_user2_id;
		//群聊带群名（客户端建群条目显示用；私聊为空串）
		thread_value["group_name"] = thread->_group_name;
		//群聊带成员数（条目显示"群名(N)"；私聊为 0）
		thread_value["member_count"] = thread->_member_count;
		//群聊带群主 uid（私聊为 0）
		thread_value["owner_id"] = thread->_owner_id;
		rtvalue["threads"].append(thread_value);
	}
}

bool LogicSystem::GetUserThreads(int64_t userId,
	int64_t lastId,
	int      pageSize,
	std::vector<std::shared_ptr<ChatThreadInfo>>& threads,
	bool& loadMore,
	int& nextLastId)
{
	return MysqlMgr::GetInstance()->GetUserThreads(userId, lastId, pageSize,
		threads, loadMore, nextLastId);
}

// 创建私聊线程：请求 {uid, other_id}，回 {error, uid, other_id, thread_id}
// 线程已存在则直接复用（靠 private_chat 的 user1+user2 唯一键去重）
void LogicSystem::CreatePrivateChat(std::shared_ptr<CSession> session, const short& msg_id, const string& msg_data)
{
	Json::Reader reader;
	Json::Value root;
	reader.parse(msg_data, root);
	auto uid = root["uid"].asInt();
	auto other_id = root["other_id"].asInt();

	Json::Value  rtvalue;
	rtvalue["error"] = ErrorCodes::Success;
	rtvalue["uid"] = uid;
	rtvalue["other_id"] = other_id;

	Defer defer([this, &rtvalue, session]() {
		std::string return_str = rtvalue.toStyledString();
		session->Send(return_str, ID_CREATE_PRIVATE_CHAT_RSP);
		});

	int thread_id = 0;
	bool res = MysqlMgr::GetInstance()->CreatePrivateChat(uid, other_id, thread_id);
	if (!res) {
		rtvalue["error"] = ErrorCodes::CREATE_CHAT_FAILED;
		return;
	}

	rtvalue["thread_id"] = thread_id;
}

// 分页加载历史消息：请求 {thread_id, message_id(上页最后一条，首页传0)}，
// 回 {error, thread_id, last_message_id, load_more, chat_datas:[...]}
void LogicSystem::LoadChatMsg(std::shared_ptr<CSession> session,
	const short& msg_id, const string& msg_data) {

	Json::Reader reader;
	Json::Value root;
	reader.parse(msg_data, root);
	auto thread_id = root["thread_id"].asInt();
	auto message_id = root["message_id"].asInt();

	Json::Value  rtvalue;
	rtvalue["error"] = ErrorCodes::Success;
	rtvalue["thread_id"] = thread_id;

	Defer defer([this, &rtvalue, session]() {
		std::string return_str = rtvalue.toStyledString();
		session->Send(return_str, ID_LOAD_CHAT_MSG_RSP);
		});

	int page_size = 10;
	// 带上当前 uid：把自己删除过的消息过滤掉
	std::shared_ptr<PageResult> res = MysqlMgr::GetInstance()->LoadChatMsg(
		thread_id, message_id, page_size, session->GetUserId());
	if (!res) {
		rtvalue["error"] = ErrorCodes::LOAD_CHAT_FAILED;
		return;
	}

	rtvalue["last_message_id"] = res->next_cursor;
	rtvalue["load_more"] = res->load_more;
	for (auto& chat : res->messages) {
		Json::Value  chat_data;
		chat_data["sender"] = chat.sender_id;
		chat_data["msg_id"] = chat.message_id;
		chat_data["thread_id"] = chat.thread_id;
		chat_data["unique_id"] = 0;
		chat_data["msg_content"] = chat.content;
		chat_data["chat_time"] = chat.chat_time;
		chat_data["status"] = chat.status;
		chat_data["msg_type"] = chat.msg_type;
		chat_data["file_size"] = static_cast<Json::Int64>(chat.file_size);
		chat_data["receiver"] = chat.recv_id;
		rtvalue["chat_datas"].append(chat_data);
	}
}

void LogicSystem::SearchInfo(shared_ptr<CSession >session, const short& msg_id, const string& msg_data)
{
	Json::Reader reader;
	Json::Value root;
	reader.parse(msg_data, root);
	auto uid_str = root["uid"].asString();
	LLOG_INFO << "user SearchInfo uid is  " << uid_str << endl;

	Json::Value  rtvalue;

	Defer defer([this, &rtvalue, session]() {
		std::string return_str = rtvalue.toStyledString();
		session->Send(return_str, ID_SEARCH_USER_RSP);
		});

	bool b_digit = isPureDigit(uid_str);
	if (b_digit) {
		GetUserByUid(uid_str, rtvalue);
	}
	else {
		GetUserByName(uid_str, rtvalue);
	}
	return;
}
void LogicSystem::AddFriendApply(shared_ptr<CSession> session, const short& msg_id, const string& msg_data)
{
	Json::Reader reader;
	Json::Value root;
	reader.parse(msg_data, root);
	auto uid = root["uid"].asInt();
	auto applyname = root["applyname"].asString();
	auto bakname = root["bakname"].asString();
	auto touid = root["touid"].asInt();
	LLOG_INFO << "user login uid is  " << uid << " applyname  is "
		<< applyname << " bakname is " << bakname << " touid is " << touid << endl;

	Json::Value  rtvalue;
	rtvalue["error"] = ErrorCodes::Success;
	Defer defer([this, &rtvalue, session]() {
		std::string return_str = rtvalue.toStyledString();
		session->Send(return_str, ID_ADD_FRIEND_RSP);
		});

	//先更新数据库
	MysqlMgr::GetInstance()->AddFriendApply(uid, touid);

	//查询redis 查找touid对应的server ip  对方可能和你在同一个server 也可能在不同的server
	auto to_str = std::to_string(touid);
	auto to_ip_key = USERIPPREFIX + to_str;
	std::string to_ip_value = "";
	bool b_ip = RedisMgr::GetInstance()->Get(to_ip_key, to_ip_value);
	if (!b_ip) {
		return;
	}
	std::string base_key = USER_BASE_INFO + std::to_string(uid);
	auto apply_info = std::make_shared<UserInfo>();
	bool b_info = GetBaseInfo(base_key, uid, apply_info);//提前查一下，把完整的信息交给rpc

	auto& cfg = ConfigMgr::Inst();
	auto self_name = cfg["SelfServer"]["Name"];//对方可能和你在同一个server 也可能在不同的server
	//直接通知对方有申请消息
	if (to_ip_value == self_name) {
		auto session = UserMgr::GetInstance()->GetSession(touid);
		if (session) {
			//在内存中则直接发送通知对方
			Json::Value  notify;
			notify["error"] = ErrorCodes::Success;
			notify["applyuid"] = uid;
			notify["name"] = applyname;
			notify["desc"] = "";
			if (b_info)
			{
				notify["icon"] = apply_info->icon;
				notify["sex"] = apply_info->sex;
				notify["nick"] = apply_info->nick;
			}
			
			std::string return_str = notify.toStyledString();
			session->Send(return_str, ID_NOTIFY_ADD_FRIEND_REQ);
		}

		return;
	}

	AddFriendReq add_req;
	add_req.set_applyuid(uid);
	add_req.set_touid(touid);
	add_req.set_name(applyname);
	add_req.set_desc("");
	if (b_info) {
		add_req.set_icon(apply_info->icon);
		add_req.set_sex(apply_info->sex);
		add_req.set_nick(apply_info->nick);
	}

	//发送通知
	ChatGrpcClient::GetInstance()->NotifyAddFriend(to_ip_value, add_req);
}
void LogicSystem::AuthFriendApply(std::shared_ptr<CSession> session, const short& msg_id, const string& msg_data)
{
	Json::Reader reader;
	Json::Value root;
	reader.parse(msg_data, root);

	auto uid = root["fromuid"].asInt();
	auto touid = root["touid"].asInt();
	auto back_name = root["back"].asString();
	LLOG_INFO << "from " << uid << " auth friend to " << touid << std::endl;

	Json::Value  rtvalue;
	rtvalue["error"] = ErrorCodes::Success;
	auto user_info = std::make_shared<UserInfo>();

	std::string base_key = USER_BASE_INFO + std::to_string(touid);
	bool b_info = GetBaseInfo(base_key, touid, user_info);
	if (b_info) {
		rtvalue["name"] = user_info->name;
		rtvalue["nick"] = user_info->nick;
		rtvalue["icon"] = user_info->icon;
		rtvalue["sex"] = user_info->sex;
		rtvalue["uid"] = touid;
	}
	else {
		rtvalue["error"] = ErrorCodes::UidInvalid;
		return;//查不到回去
	}


	Defer defer([this, &rtvalue, session]() {
		std::string return_str = rtvalue.toStyledString();
		session->Send(return_str, ID_AUTH_FRIEND_RSP);
		});

	//先更新数据库
	MysqlMgr::GetInstance()->AuthFriendApply(uid, touid);

	//更新数据库添加好友
	MysqlMgr::GetInstance()->AddFriend(uid, touid, back_name);

	//查询redis 查找touid对应的server ip
	auto to_str = std::to_string(touid);
	auto to_ip_key = USERIPPREFIX + to_str;
	std::string to_ip_value = "";
	bool b_ip = RedisMgr::GetInstance()->Get(to_ip_key, to_ip_value);
	if (!b_ip) {
		return;
	}

	auto& cfg = ConfigMgr::Inst();
	auto self_name = cfg["SelfServer"]["Name"];
	//直接通知对方有认证通过消息
	if (to_ip_value == self_name) {
		auto session = UserMgr::GetInstance()->GetSession(touid);
		if (session) {
			//在内存中则直接发送通知对方
			Json::Value  notify;
			notify["error"] = ErrorCodes::Success;
			notify["fromuid"] = uid;
			notify["touid"] = touid;
			std::string base_key = USER_BASE_INFO + std::to_string(uid);
			auto user_info = std::make_shared<UserInfo>();
			bool b_info = GetBaseInfo(base_key, uid, user_info);
			if (b_info) {
				notify["name"] = user_info->name;
				notify["nick"] = user_info->nick;
				notify["icon"] = user_info->icon;
				notify["sex"] = user_info->sex;
			}
			else {
				notify["error"] = ErrorCodes::UidInvalid;
			}


			std::string return_str = notify.toStyledString();
			session->Send(return_str, ID_NOTIFY_AUTH_FRIEND_REQ);
		}

		return;
	}


	AuthFriendReq auth_req;
	auth_req.set_fromuid(uid);
	auth_req.set_touid(touid);

	//发送通知
	ChatGrpcClient::GetInstance()->NotifyAuthFriend(to_ip_value, auth_req);
}
void LogicSystem::GetUserByUid(std::string uid_str, Json::Value& rtvalue)
{
	rtvalue["error"] = ErrorCodes::Success;

	std::string base_key = USER_BASE_INFO + uid_str;

	//优先查redis中查询用户信息
	std::string info_str = "";
	bool b_base = RedisMgr::GetInstance()->Get(base_key, info_str);
	if (b_base) {
		Json::Reader reader;
		Json::Value root;
		reader.parse(info_str, root);
		auto uid = root["uid"].asInt();
		auto name = root["name"].asString();
		auto pwd = root["pwd"].asString();
		auto email = root["email"].asString();
		auto nick = root["nick"].asString();
		auto desc = root["desc"].asString();
		auto sex = root["sex"].asInt();
		auto icon = root["icon"].asString();
		LLOG_INFO << "user  uid is  " << uid << " name  is "
			<< name << " pwd is " << pwd << " email is " << email << " icon is " << endl;

		rtvalue["uid"] = uid;
		rtvalue["pwd"] = pwd;
		rtvalue["name"] = name;
		rtvalue["email"] = email;
		rtvalue["nick"] = nick;
		rtvalue["desc"] = desc;
		rtvalue["sex"] = sex;
		rtvalue["icon"] = icon;
		return;
	}

	auto uid = std::stoi(uid_str);
	//redis中没有则查询mysql
	//查询数据库
	std::shared_ptr<UserInfo> user_info = nullptr;
	user_info = MysqlMgr::GetInstance()->GetUser(uid);
	if (user_info == nullptr) {
		rtvalue["error"] = ErrorCodes::UidInvalid;
		return;
	}

	//将数据库内容写入redis缓存
	Json::Value redis_root;
	redis_root["uid"] = user_info->uid;
	redis_root["pwd"] = user_info->pwd;
	redis_root["name"] = user_info->name;
	redis_root["email"] = user_info->email;
	redis_root["nick"] = user_info->nick;
	redis_root["desc"] = user_info->desc;
	redis_root["sex"] = user_info->sex;
	redis_root["icon"] = user_info->icon;

	RedisMgr::GetInstance()->Set(base_key, redis_root.toStyledString());

	//返回数据
	rtvalue["uid"] = user_info->uid;
	rtvalue["pwd"] = user_info->pwd;
	rtvalue["name"] = user_info->name;
	rtvalue["email"] = user_info->email;
	rtvalue["nick"] = user_info->nick;
	rtvalue["desc"] = user_info->desc;
	rtvalue["sex"] = user_info->sex;
	rtvalue["icon"] = user_info->icon;
}

void LogicSystem::GetUserByName(std::string name, Json::Value& rtvalue)
{
	rtvalue["error"] = ErrorCodes::Success;

	std::string base_key = NAME_INFO + name;

	//优先查redis中查询用户信息
	std::string info_str = "";
	bool b_base = RedisMgr::GetInstance()->Get(base_key, info_str);
	if (b_base) {
		Json::Reader reader;
		Json::Value root;
		reader.parse(info_str, root);
		auto uid = root["uid"].asInt();
		auto name = root["name"].asString();
		auto pwd = root["pwd"].asString();
		auto email = root["email"].asString();
		auto nick = root["nick"].asString();
		auto desc = root["desc"].asString();
		auto sex = root["sex"].asInt();
		auto icon = root["icon"].asString();
		LLOG_INFO << "user  uid is  " << uid << " name  is "
			<< name << " pwd is " << pwd << " email is " << email << endl;

		rtvalue["uid"] = uid;
		rtvalue["pwd"] = pwd;
		rtvalue["name"] = name;
		rtvalue["email"] = email;
		rtvalue["nick"] = nick;
		rtvalue["desc"] = desc;
		rtvalue["sex"] = sex;
		rtvalue["icon"] = icon;
		return;
	}

	//redis中没有则查询mysql
	//查询数据库
	std::shared_ptr<UserInfo> user_info = nullptr;
	user_info = MysqlMgr::GetInstance()->GetUser(name);
	if (user_info == nullptr) {
		rtvalue["error"] = ErrorCodes::UidInvalid;
		return;
	}

	//将数据库内容写入redis缓存
	Json::Value redis_root;
	redis_root["uid"] = user_info->uid;
	redis_root["pwd"] = user_info->pwd;
	redis_root["name"] = user_info->name;
	redis_root["email"] = user_info->email;
	redis_root["nick"] = user_info->nick;
	redis_root["desc"] = user_info->desc;
	redis_root["sex"] = user_info->sex;
	redis_root["icon"] = user_info->icon;

	RedisMgr::GetInstance()->Set(base_key, redis_root.toStyledString());

	//返回数据
	rtvalue["uid"] = user_info->uid;
	rtvalue["pwd"] = user_info->pwd;
	rtvalue["name"] = user_info->name;
	rtvalue["email"] = user_info->email;
	rtvalue["nick"] = user_info->nick;
	rtvalue["desc"] = user_info->desc;
	rtvalue["sex"] = user_info->sex;
	rtvalue["icon"] = user_info->icon;
}

bool LogicSystem::GetFriendApplyInfo(int to_uid, std::vector<std::shared_ptr<ApplyInfo>>& list)
{
	//从mysql获取好友申请列表
	return MysqlMgr::GetInstance()->GetApplyList(to_uid, list, 0, 10);
}

bool LogicSystem::GetFriendList(int self_id, std::vector<std::shared_ptr<UserInfo>>& user_list)
{
	//从mysql获取好友列表
	return MysqlMgr::GetInstance()->GetFriendList(self_id, user_list);
}

void LogicSystem::DealChatTextMsg(std::shared_ptr<CSession> session, const short& msg_id, const string& msg_data)
{
	Json::Reader reader;
	Json::Value root;
	reader.parse(msg_data, root);

	auto uid = root["fromuid"].asInt();
	auto touid = root["touid"].asInt();
	//会话形式（0=私聊 1=群聊；旧客户端不带该字段缺省为私聊）：
	//群消息 touid=0 无单一接收者，通知时遍历群成员逐个推
	auto form_type = root["form_type"].asInt();

	const Json::Value  arrays = root["text_array"];

	Json::Value  rtvalue;
	rtvalue["error"] = ErrorCodes::Success;

	rtvalue["fromuid"] = uid;
	rtvalue["touid"] = touid;
	//聊天线程 id：客户端打开会话前先通过 ID_CREATE_PRIVATE_CHAT_REQ 拿到
	auto thread_id = root["thread_id"].asInt();
	rtvalue["thread_id"] = thread_id;
	//1018 回包与 1019 通知共用这份 JSON，把会话形式一起带给客户端
	//（此前通知包漏带，客户端 1019 只能硬编码私聊，群消息会被解析成私聊消息）
	rtvalue["form_type"] = form_type;

	//把每条消息组织成 ChatMessage，统一落库
	std::vector<std::shared_ptr<ChatMessage>> chat_datas;
	auto timestamp = getCurrentTimestamp();
	for (const auto& txt_obj : arrays) {
		auto content = txt_obj["content"].asString();
		auto unique_id = txt_obj["unique_id"].asString();
		LLOG_DEBUG << "content is " << content << std::endl;
		LLOG_DEBUG << "unique_id is " << unique_id << std::endl;
		auto chat_msg = std::make_shared<ChatMessage>();
		chat_msg->chat_time = timestamp;
		chat_msg->sender_id = uid;
		chat_msg->recv_id = touid;
		chat_msg->unique_id = unique_id;
		chat_msg->thread_id = thread_id;
		chat_msg->content = content;
		chat_msg->status = 2;
		chat_msg->msg_type = int(ChatMsgType::TEXT);
		chat_datas.push_back(chat_msg);
	}

	// 群聊先校验发送者仍在群内，防止被踢或群已解散后仍写入残留消息
	std::vector<int> group_members;
	if (form_type == int(ChatFormType::GROUP)) {
		if (!MysqlMgr::GetInstance()->GetGroupMembers(thread_id, group_members) ||
			std::find(group_members.begin(), group_members.end(), uid) == group_members.end()) {
			rtvalue["error"] = ErrorCodes::GROUP_PERM_DENIED;
			session->Send(rtvalue.toStyledString(), ID_TEXT_CHAT_MSG_RSP);
			return;
		}
	}

	//插入数据库（回填自增 message_id，客户端靠 unique_id 匹配回执）
	MysqlMgr::GetInstance()->AddChatMsg(chat_datas);

	for (const auto& chat_data : chat_datas) {
		Json::Value  chat_msg;
		chat_msg["message_id"] = chat_data->message_id;
		chat_msg["unique_id"] = chat_data->unique_id;
		chat_msg["content"] = chat_data->content;
		chat_msg["status"] = chat_data->status;
		chat_msg["chat_time"] = chat_data->chat_time;
		rtvalue["chat_datas"].append(chat_msg);
	}

	Defer defer([this, &rtvalue, session]() {
		std::string return_str = rtvalue.toStyledString();
		session->Send(return_str, ID_TEXT_CHAT_MSG_RSP);
		});

	auto& cfg = ConfigMgr::Inst();
	auto self_name = cfg["SelfServer"]["Name"];

	// ===== day41 群消息通知：遍历群成员逐个推 1019（发送者除外）=====
	// 通知 JSON 与私聊完全同构（客户端按 thread_id 定位会话，touid 对群聊无意义），
	// 气泡发送者由每条消息的 fromuid 区分；跨节点的成员复用现有 NotifyTextChatMsg
	if (form_type == int(ChatFormType::GROUP)) {
		std::vector<int> member_uids;
		if (!MysqlMgr::GetInstance()->GetGroupMembers(thread_id, member_uids)) {
			return;
		}

		for (auto m_uid : member_uids) {
			if (m_uid == uid) {
				continue;   //发送者自己不推（回包已确认）
			}
			auto to_str = std::to_string(m_uid);
			auto to_ip_key = USERIPPREFIX + to_str;
			std::string to_ip_value = "";
			if (!RedisMgr::GetInstance()->Get(to_ip_key, to_ip_value)) {
				continue;   //成员不在线，跳过（消息已落库，登录后走历史加载）
			}

			if (to_ip_value == self_name) {
				auto m_session = UserMgr::GetInstance()->GetSession(m_uid);
				if (m_session) {
					std::string return_str = rtvalue.toStyledString();
					m_session->Send(return_str, ID_NOTIFY_TEXT_CHAT_MSG_REQ);
				}
				continue;
			}

			//成员在别的节点：gRPC 通知那台节点转发（touid 填该成员 uid）
			TextChatMsgReq text_msg_req;
			text_msg_req.set_fromuid(uid);
			text_msg_req.set_touid(m_uid);
			text_msg_req.set_thread_id(thread_id);
			for (const auto& chat_data : chat_datas) {
				auto* text_msg = text_msg_req.add_textmsgs();
				text_msg->set_unique_id(chat_data->unique_id);
				text_msg->set_msgcontent(chat_data->content);
				text_msg->set_msg_id(chat_data->message_id);
				text_msg->set_chat_time(chat_data->chat_time);
			}
			ChatGrpcClient::GetInstance()->NotifyTextChatMsg(to_ip_value, text_msg_req, rtvalue);
		}
		return;
	}

	// ===== 私聊通知（现有逻辑）：查接收者所在节点 =====
	//查询redis 查找touid对应的server ip
	auto to_str = std::to_string(touid);
	auto to_ip_key = USERIPPREFIX + to_str;
	std::string to_ip_value = "";
	bool b_ip = RedisMgr::GetInstance()->Get(to_ip_key, to_ip_value);
	if (!b_ip) {
		return;
	}

	//对方在本节点则直接发通知
	if (to_ip_value == self_name) {
		auto session = UserMgr::GetInstance()->GetSession(touid);
		if (session) {
			//在内存中则直接发送通知对方
			std::string return_str = rtvalue.toStyledString();
			session->Send(return_str, ID_NOTIFY_TEXT_CHAT_MSG_REQ);
		}

		return;
	}

	//对方在别的节点，通过 gRPC 通知那台节点转发给对方
	TextChatMsgReq text_msg_req;
	text_msg_req.set_fromuid(uid);
	text_msg_req.set_touid(touid);
	text_msg_req.set_thread_id(thread_id);
	for (const auto& chat_data : chat_datas) {
		auto* text_msg = text_msg_req.add_textmsgs();
		text_msg->set_unique_id(chat_data->unique_id);
		text_msg->set_msgcontent(chat_data->content);
		text_msg->set_msg_id(chat_data->message_id);
		text_msg->set_chat_time(chat_data->chat_time);
	}

	//发送通知
	ChatGrpcClient::GetInstance()->NotifyTextChatMsg(to_ip_value, text_msg_req, rtvalue);
}

// 1061 删除单条消息：请求 {message_id}，回包 {error, message_id}。
// 只影响当前登录用户自己的历史记录（写 chat_message_deleted），
// 不删除 chat_message 原行，也不通知对方，语义是"删除"而不是"撤回"
void LogicSystem::DeleteChatMsg(std::shared_ptr<CSession> session,
	const short& msg_id, const string& msg_data)
{
	Json::Reader reader;
	Json::Value root;
	reader.parse(msg_data, root);
	auto message_id = root["message_id"].asInt();

	Json::Value rtvalue;
	rtvalue["message_id"] = message_id;
	Defer defer([this, &rtvalue, session]() {
		std::string return_str = rtvalue.toStyledString();
		session->Send(return_str, ID_DELETE_CHAT_MSG_RSP);
		});

	int uid = session->GetUserId();
	if (message_id <= 0 || uid <= 0) {
		rtvalue["error"] = ErrorCodes::Error_Json;
		return;
	}

	bool ok = MysqlMgr::GetInstance()->DeleteChatMsgForUser(message_id, uid);
	rtvalue["error"] = ok ? ErrorCodes::Success : ErrorCodes::DELETE_CHAT_MSG_FAILED;
}

// 1020 修改个人资料：请求 {nick, desc}，回包 {error, uid, nick, desc}。
// 只改昵称和描述，用户名（登录名/唯一键）保持不动
void LogicSystem::UpdateUserInfo(std::shared_ptr<CSession> session,
	const short& msg_id, const string& msg_data)
{
	Json::Reader reader;
	Json::Value root;
	reader.parse(msg_data, root);
	auto nick = root["nick"].asString();
	auto desc = root["desc"].asString();
	int uid = session->GetUserId();

	Json::Value rtvalue;
	rtvalue["uid"] = uid;
	rtvalue["nick"] = nick;
	rtvalue["desc"] = desc;
	Defer defer([this, &rtvalue, session]() {
		std::string return_str = rtvalue.toStyledString();
		session->Send(return_str, ID_UPDATE_USER_INFO_RSP);
		});

	// 昵称不能为空；长度按 DB varchar(255) 截断，避免超长 SQL 报错
	if (uid <= 0 || nick.empty()) {
		rtvalue["error"] = ErrorCodes::Error_Json;
		return;
	}
	if (nick.size() > 64) {
		nick.resize(64);
	}
	if (desc.size() > 255) {
		desc.resize(255);
	}

	bool ok = MysqlMgr::GetInstance()->UpdateUserInfo(uid, nick, desc);
	if (!ok) {
		rtvalue["error"] = ErrorCodes::UPDATE_USER_INFO_FAILED;
		return;
	}

	// 刷新 Redis 用户缓存：下次登录/好友列表拉取能看到新昵称/描述
	auto user_info = MysqlMgr::GetInstance()->GetUser(uid);
	if (user_info != nullptr) {
		Json::Value redis_root;
		redis_root["uid"] = uid;
		redis_root["pwd"] = user_info->pwd;
		redis_root["name"] = user_info->name;
		redis_root["email"] = user_info->email;
		redis_root["nick"] = user_info->nick;
		redis_root["desc"] = user_info->desc;
		redis_root["sex"] = user_info->sex;
		redis_root["icon"] = user_info->icon;
		RedisMgr::GetInstance()->Set(USER_BASE_INFO + std::to_string(uid),
			redis_root.toStyledString());
	}

	rtvalue["error"] = ErrorCodes::Success;
	rtvalue["nick"] = nick;
	rtvalue["desc"] = desc;
}

// 1063 设置好友备注：请求 {friend_uid, remark}。
// 只写 self_id → friend_id 这一行的 back 列，对方视角不受影响
void LogicSystem::SetFriendRemark(std::shared_ptr<CSession> session,
	const short& msg_id, const string& msg_data)
{
	Json::Reader reader;
	Json::Value root;
	reader.parse(msg_data, root);
	auto friend_uid = root["friend_uid"].asInt();
	auto remark = root["remark"].asString();
	int uid = session->GetUserId();

	Json::Value rtvalue;
	rtvalue["friend_uid"] = friend_uid;
	rtvalue["remark"] = remark;
	Defer defer([this, &rtvalue, session]() {
		std::string return_str = rtvalue.toStyledString();
		session->Send(return_str, ID_SET_FRIEND_REMARK_RSP);
		});

	if (uid <= 0 || friend_uid <= 0 || friend_uid == uid) {
		rtvalue["error"] = ErrorCodes::Error_Json;
		return;
	}
	if (remark.size() > 255) {
		remark.resize(255);
		rtvalue["remark"] = remark;
	}

	bool ok = MysqlMgr::GetInstance()->UpdateFriendRemark(uid, friend_uid, remark);
	rtvalue["error"] = ok ? ErrorCodes::Success : ErrorCodes::UPDATE_FRIEND_FAILED;
}

// 1065 删除好友（双向删除 + 彻底清空聊天记录 + 实时通知对方）：请求 {friend_uid}
void LogicSystem::DeleteFriend(std::shared_ptr<CSession> session,
	const short& msg_id, const string& msg_data)
{
	Json::Reader reader;
	Json::Value root;
	reader.parse(msg_data, root);
	auto friend_uid = root["friend_uid"].asInt();
	int uid = session->GetUserId();

	Json::Value rtvalue;
	rtvalue["friend_uid"] = friend_uid;
	Defer defer([this, &rtvalue, session]() {
		std::string return_str = rtvalue.toStyledString();
		session->Send(return_str, ID_DELETE_FRIEND_RSP);
		});

	if (uid <= 0 || friend_uid <= 0 || friend_uid == uid) {
		rtvalue["error"] = ErrorCodes::Error_Json;
		return;
	}

	// AI 助手是固定好友，不允许删除
	if (friend_uid == AI_BOT_UID) {
		rtvalue["error"] = ErrorCodes::DELETE_FRIEND_FAILED;
		return;
	}

	bool ok = MysqlMgr::GetInstance()->DeleteFriendBothSides(uid, friend_uid);
	rtvalue["error"] = ok ? ErrorCodes::Success : ErrorCodes::DELETE_FRIEND_FAILED;
	if (!ok) {
		return;
	}

	// 实时通知对方：把发起删除方 uid 推过去，对方客户端立即同步移除好友和聊天记录
	Json::Value notify;
	notify["error"] = ErrorCodes::Success;
	notify["friend_uid"] = uid;
	PushNotifyToUser(friend_uid, ID_NOTIFY_DELETE_FRIEND_REQ, notify.toStyledString());
}

// 1035 图片聊天消息：与文本消息"先入库再转发"不同，图片消息只入库+回包，
// 不在这里通知对方——收图通知（1039）由资源服务器在图片文件全部落盘后
// 通过 gRPC NotifyChatImgMsg 反向触发（老师版设计：保证对方收到通知时图片可下载）。
// 入库 status=0（资源未传完），文件传完后由 ResourceServer 的 UpdateUploadStatus 置 2
void LogicSystem::DealChatImgMsg(std::shared_ptr<CSession> session, const short& msg_id, const string& msg_data)
{
	Json::Reader reader;
	Json::Value root;
	reader.parse(msg_data, root);

	auto uid = root["fromuid"].asInt();
	auto touid = root["touid"].asInt();
	auto thread_id = root["thread_id"].asInt();
	auto md5 = root["md5"].asString();
	auto unique_name = root["name"].asString();
	auto unique_id = root["unique_id"].asString();
	auto original_name = root["file_name"].asString();   //原始文件名（文件消息才有）
	//消息类型（1=图片 3=文件）：图片与文件共用 1035/1037/1039 这套链路，
	//服务端只按类型入库，落盘/通知逻辑完全复用
	auto msg_type = root["msg_type"].asInt();
	if (msg_type != int(ChatMsgType::PIC) && msg_type != int(ChatMsgType::FILE)) {
		msg_type = int(ChatMsgType::PIC);   //非法值兜底为图片
	}
	//文件大小：图片/文件消息都要入库，历史记录里文件卡片才能显示真实大小
	auto total_size = root["total_size"].asInt64();

	Json::Value rtvalue;
	rtvalue["error"] = ErrorCodes::Success;
	rtvalue["fromuid"] = uid;
	rtvalue["touid"] = touid;
	rtvalue["thread_id"] = thread_id;
	rtvalue["md5"] = md5;
	rtvalue["unique_name"] = unique_name;
	rtvalue["unique_id"] = unique_id;

	auto timestamp = getCurrentTimestamp();
	rtvalue["chat_time"] = timestamp;

	//入库：图片消息 content=唯一文件名；文件消息 content="唯一文件名|原始文件名"
	//（| 分隔——unique_name 是 uuid 不含 |；下游通知/历史加载统一拆分）
	auto content = unique_name;
	if (msg_type == int(ChatMsgType::FILE) && !original_name.empty()) {
		content = unique_name + "|" + original_name;
	}

	auto chat_msg = std::make_shared<ChatMessage>();
	chat_msg->chat_time = timestamp;
	chat_msg->sender_id = uid;
	chat_msg->recv_id = touid;
	chat_msg->unique_id = unique_id;
	chat_msg->thread_id = thread_id;
	chat_msg->content = content;
	chat_msg->status = 0;   //资源未上传完成
	chat_msg->msg_type = msg_type;
	chat_msg->file_size = total_size;

	std::vector<std::shared_ptr<ChatMessage>> chat_datas;
	chat_datas.push_back(chat_msg);
	//插入数据库（回填自增 message_id，客户端拿到它才发 1037 传文件）
	MysqlMgr::GetInstance()->AddChatMsg(chat_datas);

	rtvalue["message_id"] = chat_msg->message_id;
	// 回包状态给 2（已送达），与文本消息 1018 的 UI 语义保持一致：
	// 图片消息此时已入库、服务端已接受，发送方气泡应显示绿色勾，而不是未读灰圈。
	// 注意 DB 里仍然写 0（资源未传完），由资源服务器在 1037 落盘完成后改成 2，
	// 历史记录重新加载时读到的就是 2
	rtvalue["status"] = 2;   //2=已送达（与文本消息状态码一致）

	Defer defer([this, &rtvalue, session]() {
		std::string return_str = rtvalue.toStyledString();
		session->Send(return_str, ID_IMG_CHAT_MSG_RSP);
		});
}

// 统一实时通知投递：在线且在本节点直接写 session，在其他节点走 gRPC ForwardNotify
void LogicSystem::PushNotifyToUser(int to_uid, short msg_id, const std::string& payload)
{
	if (to_uid <= 0) {
		return;
	}
	auto to_ip_key = USERIPPREFIX + std::to_string(to_uid);
	std::string to_ip_value;
	if (!RedisMgr::GetInstance()->Get(to_ip_key, to_ip_value) || to_ip_value.empty()) {
		return;
	}
	auto self_name = ConfigMgr::Inst()["SelfServer"]["Name"];
	if (to_ip_value == self_name) {
		auto peer_session = UserMgr::GetInstance()->GetSession(to_uid);
		if (peer_session) {
			peer_session->Send(payload, msg_id);
		}
		return;
	}
	ChatGrpcClient::GetInstance()->ForwardNotify(to_ip_value, to_uid, msg_id, payload);
}

// 1055 建群：发起人自动为群主（owner_id = uid），建群成功后实时推送 1067 给所有受邀在线成员
void LogicSystem::DealCreateGroup(std::shared_ptr<CSession> session, const short& msg_id, const string& msg_data)
{
	Json::Reader reader;
	Json::Value root;
	reader.parse(msg_data, root);

	int uid = session->GetUserId();
	if (uid <= 0) {
		uid = root["uid"].asInt();
	}
	auto name = root["name"].asString();

	Json::Value rtvalue;
	rtvalue["error"] = ErrorCodes::Success;
	Defer defer([this, &rtvalue, session]() {
		std::string return_str = rtvalue.toStyledString();
		session->Send(return_str, ID_CREATE_GROUP_RSP);
		});

	// 受邀成员列表（去重、排除发起人自己与 AI 助手）
	std::vector<int> member_uids;
	for (const auto& v : root["member_uids"]) {
		int m_uid = v.asInt();
		if (m_uid <= 0 || m_uid == uid || m_uid == AI_BOT_UID) {
			continue;
		}
		if (std::find(member_uids.begin(), member_uids.end(), m_uid) == member_uids.end()) {
			member_uids.push_back(m_uid);
		}
	}
	// 群至少要有发起人之外的一个真实成员
	if (uid <= 0 || name.empty() || member_uids.empty()) {
		rtvalue["error"] = ErrorCodes::CREATE_CHAT_FAILED;
		return;
	}

	int thread_id = 0;
	bool res = MysqlMgr::GetInstance()->CreateGroup(uid, name, member_uids, thread_id);
	if (!res) {
		rtvalue["error"] = ErrorCodes::CREATE_CHAT_FAILED;
		return;
	}

	rtvalue["thread_id"] = thread_id;
	rtvalue["name"] = name;
	rtvalue["owner_id"] = uid;
	//回传全部成员（含发起人），客户端可显示"共 N 人"
	rtvalue["member_uids"].append(uid);
	for (auto m_uid : member_uids) {
		rtvalue["member_uids"].append(m_uid);
	}

	// 实时推送 1067 给所有受邀在线成员（含跨节点）
	std::string notify_str = rtvalue.toStyledString();
	for (auto m_uid : member_uids) {
		PushNotifyToUser(m_uid, ID_NOTIFY_CREATE_GROUP_REQ, notify_str);
	}
}

// 1068 拉取群成员列表：请求 {thread_id}，回 1069 {error, thread_id, owner_id, group_name, members:[...]}
void LogicSystem::GetGroupMembersHandler(std::shared_ptr<CSession> session,
	const short& msg_id, const string& msg_data)
{
	Json::Reader reader;
	Json::Value root;
	reader.parse(msg_data, root);
	int thread_id = root["thread_id"].asInt();
	int uid = session->GetUserId();

	Json::Value rtvalue;
	rtvalue["thread_id"] = thread_id;
	Defer defer([this, &rtvalue, session]() {
		session->Send(rtvalue.toStyledString(), ID_GET_GROUP_MEMBERS_RSP);
		});

	if (uid <= 0 || thread_id <= 0) {
		rtvalue["error"] = ErrorCodes::Error_Json;
		return;
	}

	int owner_id = 0;
	std::string group_name;
	std::vector<GroupMemberInfo> members;
	if (!MysqlMgr::GetInstance()->GetGroupDetail(thread_id, owner_id, group_name, members)) {
		rtvalue["error"] = ErrorCodes::GROUP_OP_FAILED;
		return;
	}

	// 校验请求者确实在群内
	bool in_group = false;
	for (const auto& m : members) {
		if (m.uid == uid) {
			in_group = true;
			break;
		}
	}
	if (!in_group) {
		rtvalue["error"] = ErrorCodes::GROUP_PERM_DENIED;
		return;
	}

	rtvalue["error"] = ErrorCodes::Success;
	rtvalue["owner_id"] = owner_id;
	rtvalue["group_name"] = group_name;
	for (const auto& m : members) {
		Json::Value item;
		item["uid"] = m.uid;
		item["name"] = m.name;
		item["nick"] = m.nick;
		item["icon"] = m.icon;
		rtvalue["members"].append(item);
	}
}

// 1070 群主踢人：请求 {thread_id, target_uid}，回 1071，并实时推送 1072 给被踢者与群内在线成员
void LogicSystem::KickGroupMemberHandler(std::shared_ptr<CSession> session,
	const short& msg_id, const string& msg_data)
{
	Json::Reader reader;
	Json::Value root;
	reader.parse(msg_data, root);
	int thread_id = root["thread_id"].asInt();
	int target_uid = root["target_uid"].asInt();
	int uid = session->GetUserId();

	Json::Value rtvalue;
	rtvalue["thread_id"] = thread_id;
	rtvalue["target_uid"] = target_uid;
	Defer defer([this, &rtvalue, session]() {
		session->Send(rtvalue.toStyledString(), ID_KICK_GROUP_MEMBER_RSP);
		});

	if (uid <= 0 || thread_id <= 0 || target_uid <= 0 || target_uid == uid) {
		rtvalue["error"] = ErrorCodes::Error_Json;
		return;
	}

	std::string group_name;
	std::vector<int> remain_members;
	int err_code = ErrorCodes::GROUP_OP_FAILED;
	if (!MysqlMgr::GetInstance()->KickGroupMember(thread_id, uid, target_uid, group_name, remain_members, err_code)) {
		rtvalue["error"] = err_code;
		return;
	}

	int new_count = static_cast<int>(remain_members.size());
	rtvalue["error"] = ErrorCodes::Success;
	rtvalue["group_name"] = group_name;
	rtvalue["member_count"] = new_count;

	Json::Value notify;
	notify["error"] = ErrorCodes::Success;
	notify["thread_id"] = thread_id;
	notify["target_uid"] = target_uid;
	notify["operator_uid"] = uid;
	notify["group_name"] = group_name;
	notify["member_count"] = new_count;
	std::string notify_str = notify.toStyledString();

	// 通知被踢的人
	PushNotifyToUser(target_uid, ID_NOTIFY_KICK_GROUP_MEMBER_REQ, notify_str);
	// 通知群内其余在线成员（刷新人数）
	for (int m_uid : remain_members) {
		if (m_uid == uid) {
			continue;
		}
		PushNotifyToUser(m_uid, ID_NOTIFY_KICK_GROUP_MEMBER_REQ, notify_str);
	}
}

// 1073 群主解散群聊：请求 {thread_id}，回 1074，并彻底清空聊天记录且实时推送 1075 给所有成员
void LogicSystem::DissolveGroupHandler(std::shared_ptr<CSession> session,
	const short& msg_id, const string& msg_data)
{
	Json::Reader reader;
	Json::Value root;
	reader.parse(msg_data, root);
	int thread_id = root["thread_id"].asInt();
	int uid = session->GetUserId();

	Json::Value rtvalue;
	rtvalue["thread_id"] = thread_id;
	Defer defer([this, &rtvalue, session]() {
		session->Send(rtvalue.toStyledString(), ID_DISSOLVE_GROUP_RSP);
		});

	if (uid <= 0 || thread_id <= 0) {
		rtvalue["error"] = ErrorCodes::Error_Json;
		return;
	}

	std::string group_name;
	std::vector<int> members;
	int err_code = ErrorCodes::GROUP_OP_FAILED;
	if (!MysqlMgr::GetInstance()->DissolveGroup(thread_id, uid, group_name, members, err_code)) {
		rtvalue["error"] = err_code;
		return;
	}

	rtvalue["error"] = ErrorCodes::Success;
	rtvalue["group_name"] = group_name;

	Json::Value notify;
	notify["error"] = ErrorCodes::Success;
	notify["thread_id"] = thread_id;
	notify["owner_id"] = uid;
	notify["group_name"] = group_name;
	std::string notify_str = notify.toStyledString();

	for (int m_uid : members) {
		if (m_uid == uid) {
			continue;
		}
		PushNotifyToUser(m_uid, ID_NOTIFY_DISSOLVE_GROUP_REQ, notify_str);
	}
}

// 1077 非群主主动退出群聊：请求 {thread_id}，回 1078，并推送 1079 给群内其余在线成员刷新人数
void LogicSystem::QuitGroupHandler(std::shared_ptr<CSession> session,
	const short& msg_id, const string& msg_data)
{
	Json::Reader reader;
	Json::Value root;
	reader.parse(msg_data, root);
	int thread_id = root["thread_id"].asInt();
	int uid = session->GetUserId();

	Json::Value rtvalue;
	rtvalue["thread_id"] = thread_id;
	Defer defer([this, &rtvalue, session]() {
		session->Send(rtvalue.toStyledString(), ID_QUIT_GROUP_RSP);
		});

	if (uid <= 0 || thread_id <= 0) {
		rtvalue["error"] = ErrorCodes::Error_Json;
		return;
	}

	std::string group_name;
	std::vector<int> remain_members;
	int err_code = ErrorCodes::GROUP_OP_FAILED;
	if (!MysqlMgr::GetInstance()->QuitGroup(thread_id, uid, group_name, remain_members, err_code)) {
		rtvalue["error"] = err_code;
		return;
	}

	int new_count = static_cast<int>(remain_members.size());
	rtvalue["error"] = ErrorCodes::Success;
	rtvalue["group_name"] = group_name;
	rtvalue["member_count"] = new_count;

	Json::Value notify;
	notify["error"] = ErrorCodes::Success;
	notify["thread_id"] = thread_id;
	notify["uid"] = uid;
	notify["group_name"] = group_name;
	notify["member_count"] = new_count;
	std::string notify_str = notify.toStyledString();

	for (int m_uid : remain_members) {
		if (m_uid == uid) {
			continue;
		}
		PushNotifyToUser(m_uid, ID_NOTIFY_QUIT_GROUP_REQ, notify_str);
	}
}


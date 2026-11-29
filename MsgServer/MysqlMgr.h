#pragma once
#include "const.h"
#include "MysqlDao.h"
#include "Singleton.h"
class MysqlMgr: public Singleton<MysqlMgr>
{
	friend class Singleton<MysqlMgr>;
public:
	~MysqlMgr();
	int RegUser(const std::string& name, const std::string& email,  const std::string& pwd);
	bool CheckEmail(const std::string& name, const std::string & email);
	bool UpdatePwd(const std::string& name, const std::string& email);
	bool CheckPwd(const std::string& name, const std::string& pwd, UserInfo& userInfo);
	bool AddFriendApply(const int& from, const int& to);
	bool GetApplyList(int touid, std::vector<std::shared_ptr<ApplyInfo>>& applyList, int begin, int limit = 10);
	bool AuthFriendApply(const int& from, const int& to);
	bool AddFriend(const int& from, const int& to, std::string back_name);
	bool GetFriendList(int self_id, std::vector<std::shared_ptr<UserInfo> >& user_info);
	std::shared_ptr<UserInfo> GetUser(int uid);
	std::shared_ptr<UserInfo> GetUser(std::string name);

	bool GetUserThreads(
		int64_t userId,
		int64_t lastId,
		int      pageSize,
		std::vector<std::shared_ptr<ChatThreadInfo>>& threads,
		bool& loadMore,
		int& nextLastId);
	bool CreatePrivateChat(int user1_id, int user2_id, int& thread_id);
	// day41 群聊
	bool CreateGroup(int creator_uid, const std::string& name,
		const std::vector<int>& member_uids, int& thread_id) {
		return _dao.CreateGroup(creator_uid, name, member_uids, thread_id);
	}
	bool GetGroupMembers(int thread_id, std::vector<int>& member_uids) {
		return _dao.GetGroupMembers(thread_id, member_uids);
	}
	bool GetGroupDetail(int thread_id, int& owner_id, std::string& group_name,
		std::vector<GroupMemberInfo>& members) {
		return _dao.GetGroupDetail(thread_id, owner_id, group_name, members);
	}
	bool KickGroupMember(int thread_id, int owner_uid, int target_uid,
		std::string& group_name, std::vector<int>& remain_member_uids, int& err_code) {
		return _dao.KickGroupMember(thread_id, owner_uid, target_uid, group_name, remain_member_uids, err_code);
	}
	bool DissolveGroup(int thread_id, int owner_uid, std::string& group_name,
		std::vector<int>& member_uids, int& err_code) {
		return _dao.DissolveGroup(thread_id, owner_uid, group_name, member_uids, err_code);
	}
	bool QuitGroup(int thread_id, int uid, std::string& group_name,
		std::vector<int>& remain_member_uids, int& err_code) {
		return _dao.QuitGroup(thread_id, uid, group_name, remain_member_uids, err_code);
	}
	std::shared_ptr<PageResult> LoadChatMsg(int threadId, int lastId, int pageSize, int uid);
	bool AddChatMsg(std::vector<std::shared_ptr<ChatMessage>>& chat_datas);
	bool DeleteChatMsgForUser(int messageId, int uid) {
		return _dao.DeleteChatMsgForUser(messageId, uid);
	}
	bool UpdateUserInfo(int uid, const std::string& nick, const std::string& desc) {
		return _dao.UpdateUserInfo(uid, nick, desc);
	}
	bool UpdateFriendRemark(int selfId, int friendId, const std::string& remark) {
		return _dao.UpdateFriendRemark(selfId, friendId, remark);
	}
	bool DeleteFriendBothSides(int selfId, int friendId) {
		return _dao.DeleteFriendBothSides(selfId, friendId);
	}
	bool EnsureFriend(int selfId, int friendId) {
		return _dao.EnsureFriend(selfId, friendId);
	}
private:
	MysqlMgr();
	MysqlDao  _dao;
};


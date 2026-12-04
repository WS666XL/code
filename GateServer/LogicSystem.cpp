// LogicSystem.cpp —— 路由中心的函数实现
#include "LogicSystem.h"
#include "Logger.h"
#include"HttpConnection.h"
#include"VarifyGrpcClient.h"
#include"RedisMgr.h"
#include"MysqlMgr.h"
#include"StatusGrpcClient.h"

// 与客户端 global.cpp 的 xorString 保持一致：key = 字符串长度 % 255，逐字符异或。
// 该变换自逆——对密文再异或一次即还原明文，所以客户端加密发送、服务端在此解密。
// 注意：注册/登录/重置三个接口的密码都要走这一步，库里始终存明文。
static std::string XorString(const std::string& input) {
    std::string result = input;
    unsigned short xor_code = static_cast<unsigned short>(input.length() % 255);
    for (auto& c : result) {
        c = static_cast<char>(static_cast<unsigned char>(c) ^ xor_code);
    }
    return result;
}

// 注册 GET 接口：insert 遇重复 key 不覆盖（[] 会覆盖）
void LogicSystem::RegGet(std::string url, HttpHandler handler) {
    _get_handlers.insert(make_pair(url, handler));
}
// 注册 POST 接口：insert 遇重复 key 不覆盖（[] 会覆盖）
void LogicSystem::RegPost(std::string url, HttpHandler handler) {
    _post_handlers.insert(make_pair(url, handler));
}
// 构造函数：单例只执行一次，路由表只初始化一次；新增接口在此加一行
LogicSystem::LogicSystem() {
    // 测试接口：http://127.0.0.1:8080/get_test
    RegGet("/get_test", [](std::shared_ptr<HttpConnection> connection) {
        // 往响应 body 写字符串，最终回到浏览器（可访问私有 _response 是因 LogicSystem 为友元）
        beast::ostream(connection->_response.body()) << "receive get_test req"<<std::endl;
        int i = 0;
        for (auto& elem : connection->_get_params) {
            i++;
            beast::ostream(connection->_response.body()) << "param" << i << " key is " << elem.first;
            beast::ostream(connection->_response.body()) << ", " << " value is " << elem.second << std::endl;
        }
        });
    // ── POST /get_varifycode：前端提交邮箱 → 后端用 gRPC 找 VarifyServer 要验证码 → 以 JSON 回给前端
    // 这里是 HTTP 与 gRPC 的「交界处」：左边是 HTTP 请求体，右边会变成一次真实 RPC 调用
    RegPost("/get_varifycode", [](std::shared_ptr<HttpConnection> connection) {
        // 把 HTTP 请求体整个读成字符串（前端发来的 JSON）
        auto body_str = boost::beast::buffers_to_string(connection->_request.body().data());
        LLOG_INFO << "receive body is " << body_str << std::endl;
        connection->_response.set(http::field::content_type, "text/json");   // 告知浏览器本次回的是 JSON
        //设置响应的内容类型；这里建议改为 "application/json"
        Json::Value root;         // 待返回的 JSON
        Json::Reader reader;      // JSON 解析器
        Json::Value src_root;     // 解析结果
        bool parse_success = reader.parse(body_str, src_root);
        if (!parse_success) {
            LLOG_INFO << "Failed to parse JSON data!" << std::endl;
            root["error"] = ErrorCodes::Error_Json;
            std::string jsonstr = root.toStyledString();
            beast::ostream(connection->_response.body()) << jsonstr;
            return true;
        }
        

        if (!src_root.isMember("email")) {          // 字段缺失（isMember 判存在，不能写成 src_root["email"] 直接判）
            LLOG_INFO << "Missing 'email' field in JSON data!" << std::endl;
            root["error"] = ErrorCodes::Error_Json;    // 1001
            std::string jsonstr = root.toStyledString();
            beast::ostream(connection->_response.body()) << jsonstr;
            return true;                                 // 返回 true 才会走 200 OK，错误码靠 body 里的 error 表达
        }
        auto email = src_root["email"].asString();
        // ↓ 关键一步：本次 HTTP 请求在这里被转成一次 gRPC 调用
        // GetInstance() 拿全局唯一客户端，GetVarifyCode() 阻塞等 VarifyServer 返回
        // 调用链：GetVarifyCode → 填 GetVarifyReq → Channel 发 HTTP/2 → 服务端处理 → 反序列化进 GetVarifyRsp
        GetVarifyRsp rsp = VerifyGrpcClient::GetInstance()->GetVarifyCode(email);
        LLOG_INFO << "email is " << email << std::endl;
        root["error"] = rsp.error();   // 0 = 成功（rsp.error 目前未回填，后续可改成 root["error"] = rsp.error）
        root["email"] = src_root["email"];
        std::string jsonstr = root.toStyledString();
        beast::ostream(connection->_response.body()) << jsonstr;
        return true;
        });

    RegPost("/user_register", [](std::shared_ptr<HttpConnection> connection) {
        auto body_str = boost::beast::buffers_to_string(connection->_request.body().data());
        LLOG_INFO << "receive body is " << body_str << std::endl;
        connection->_response.set(http::field::content_type, "text/json");
        Json::Value root;
        Json::Reader reader;
        Json::Value src_root;
        bool parse_success = reader.parse(body_str, src_root);
        if (!parse_success) {
            LLOG_INFO << "Failed to parse JSON data!" << std::endl;
            root["error"] = ErrorCodes::Error_Json;
            std::string jsonstr = root.toStyledString();
            beast::ostream(connection->_response.body()) << jsonstr;
            return true;
        }
        /*auto email = src_root["email"].asString();
        auto name = src_root["user"].asString();
        auto pwd = src_root["passwd"].asString();
        auto confirm = src_root["confirm"].asString();

        if (!src_root.isMember("email")) {
            LLOG_INFO << "Failed to parse JSON data!" << std::endl;
            root["error"] = ErrorCodes::Error_Json;
            std::string jsonstr = root.toStyledString();
            beast::ostream(connection->_response.body()) << jsonstr;
            return true;
        }*/


        auto email = src_root["email"].asString();
        auto name = src_root["user"].asString();
        // 客户端发来的是异或加密后的密码，解密回明文再校验/入库
        auto pwd = XorString(src_root["passwd"].asString());
        auto confirm = XorString(src_root["confirm"].asString());
        auto icon = src_root["icon"].asString();

        if (pwd != confirm) {
            LLOG_INFO << "password err " << std::endl;
            root["error"] = ErrorCodes::PasswdErr;
            std::string jsonstr = root.toStyledString();
            beast::ostream(connection->_response.body()) << jsonstr;
            return true;
        }

        //先查找redis中email对应的验证码是否合理
        std::string  varify_code;
        bool b_get_varify = RedisMgr::GetInstance()->Get(CODEPREFIX+src_root["email"].asString(), varify_code);
        if (!b_get_varify) {
            LLOG_INFO << " get varify code expired" << std::endl;
            root["error"] = ErrorCodes::VarifyExpired;
            std::string jsonstr = root.toStyledString();
            beast::ostream(connection->_response.body()) << jsonstr;
            return true;
        }

        if (varify_code != src_root["varifycode"].asString()) {
            LLOG_INFO << " varify code error" << std::endl;
            root["error"] = ErrorCodes::VarifyCodeErr;
            std::string jsonstr = root.toStyledString();
            beast::ostream(connection->_response.body()) << jsonstr;
            return true;
        }
        /*
        //访问redis查找
        bool b_usr_exist = RedisMgr::GetInstance()->ExistsKey(src_root["user"].asString());
        if (b_usr_exist) {
            LLOG_INFO << " user exist" << std::endl;
            root["error"] = ErrorCodes::UserExist;
            std::string jsonstr = root.toStyledString();
            beast::ostream(connection->_response.body()) << jsonstr;
            return true;
        }

       
        */

        //查找数据库判断用户是否存在
        //int uid = MysqlMgr::GetInstance()->RegUser(name, email, pwd);
        int uid = MysqlMgr::GetInstance()->RegUser(name, email, pwd, icon);
        if (uid == 0 || uid == -1) {
            LLOG_INFO << " user or email exist" << std::endl;
            root["error"] = ErrorCodes::UserExist;
            std::string jsonstr = root.toStyledString();
            beast::ostream(connection->_response.body()) << jsonstr;
            return true;
        }
       /* root["error"] = 0;
        root["uid"] = uid;
        root["email"] = email;
        root["user"] = name;
        root["passwd"] = pwd;
        root["confirm"] = confirm;
        root["varifycode"] = src_root["varifycode"].asString();*/
        root["error"] = 0;
        root["uid"] = uid;
        root["email"] = email;
        root["user"] = name;
        root["passwd"] = pwd;
        root["confirm"] = confirm;
        root["icon"] = icon;
        root["varifycode"] = src_root["varifycode"].asString();
        std::string jsonstr = root.toStyledString();
        beast::ostream(connection->_response.body()) << jsonstr;
        return true;
        });

    //重置回调逻辑
    RegPost("/reset_pwd", [](std::shared_ptr<HttpConnection> connection) {
        auto body_str = boost::beast::buffers_to_string(connection->_request.body().data());
        LLOG_INFO << "receive body is " << body_str << std::endl;
        connection->_response.set(http::field::content_type, "text/json");
        Json::Value root;
        Json::Reader reader;
        Json::Value src_root;
        bool parse_success = reader.parse(body_str, src_root);
        if (!parse_success) {
            LLOG_INFO << "Failed to parse JSON data!" << std::endl;
            root["error"] = ErrorCodes::Error_Json;
            std::string jsonstr = root.toStyledString();
            beast::ostream(connection->_response.body()) << jsonstr;
            return true;
        }

        auto email = src_root["email"].asString();
        auto name = src_root["user"].asString();
        // 新密码是客户端异或加密后的密文，解密回明文再入库
        auto pwd = XorString(src_root["passwd"].asString());

        //先查找redis中email对应的验证码是否合理
        std::string  varify_code;
        bool b_get_varify = RedisMgr::GetInstance()->Get(CODEPREFIX + src_root["email"].asString(), varify_code);
        if (!b_get_varify) {
            LLOG_INFO << " get varify code expired" << std::endl;
            root["error"] = ErrorCodes::VarifyExpired;
            std::string jsonstr = root.toStyledString();
            beast::ostream(connection->_response.body()) << jsonstr;
            return true;
        }

        if (varify_code != src_root["varifycode"].asString()) {
            LLOG_INFO << " varify code error" << std::endl;
            root["error"] = ErrorCodes::VarifyCodeErr;
            std::string jsonstr = root.toStyledString();
            beast::ostream(connection->_response.body()) << jsonstr;
            return true;
        }
        //查询数据库判断用户名和邮箱是否匹配
        bool email_valid = MysqlMgr::GetInstance()->CheckEmail(name, email);
        if (!email_valid) {
            LLOG_INFO << " user email not match" << std::endl;
            root["error"] = ErrorCodes::EmailNotMatch;
            std::string jsonstr = root.toStyledString();
            beast::ostream(connection->_response.body()) << jsonstr;
            return true;
        }

        //更新密码为最新密码
        bool b_up = MysqlMgr::GetInstance()->UpdatePwd(name, pwd);
        if (!b_up) {
            LLOG_INFO << " update pwd failed" << std::endl;
            root["error"] = ErrorCodes::PasswdUpFailed;
            std::string jsonstr = root.toStyledString();
            beast::ostream(connection->_response.body()) << jsonstr;
            return true;
        }

        LLOG_INFO << "succeed to update password" << pwd << std::endl;
        root["error"] = 0;
        root["email"] = email;
        root["user"] = name;
        root["passwd"] = pwd;
        root["varifycode"] = src_root["varifycode"].asString();
        std::string jsonstr = root.toStyledString();
        beast::ostream(connection->_response.body()) << jsonstr;
        return true;
        });

    //用户登录逻辑
    RegPost("/user_login", [](std::shared_ptr<HttpConnection> connection) {
        auto body_str = boost::beast::buffers_to_string(connection->_request.body().data());
        LLOG_DEBUG << "receive login body length=" << body_str.size() << std::endl;
        connection->_response.set(http::field::content_type, "text/json");
        Json::Value root;
        Json::Reader reader;
        Json::Value src_root;
        bool parse_success = reader.parse(body_str, src_root);
        if (!parse_success) {
            LLOG_INFO << "Failed to parse JSON data!" << std::endl;
            root["error"] = ErrorCodes::Error_Json;
            std::string jsonstr = root.toStyledString();
            beast::ostream(connection->_response.body()) << jsonstr;
            return true;
        }

        auto email = src_root["email"].asString();
        // 客户端发来的是异或加密后的密码，解密回明文再和库里的比对
        auto pwd = XorString(src_root["passwd"].asString());
        UserInfo userInfo;
        //查询数据库判断用户名和密码是否匹配
        bool pwd_valid = MysqlMgr::GetInstance()->CheckPwd(email, pwd, userInfo);
        if (!pwd_valid) {
            LLOG_INFO << " user pwd not match" << std::endl;
            root["error"] = ErrorCodes::PasswdInvalid;
            std::string jsonstr = root.toStyledString();
            beast::ostream(connection->_response.body()) << jsonstr;
            return true;
        }

        //查询StatusServer找到合适的连接
        auto reply = StatusGrpcClient::GetInstance()->GetChatServer(userInfo.uid);
        if (reply.error()) {
            LLOG_INFO << " grpc get chat server failed, error is " << reply.error() << std::endl;
            root["error"] = ErrorCodes::RPCFailed;
            std::string jsonstr = root.toStyledString();
            beast::ostream(connection->_response.body()) << jsonstr;
            return true;
        }

        LLOG_DEBUG << "succeed to load userinfo uid is " << userInfo.uid << std::endl;
        root["error"] = 0;
        root["email"] = email;
        root["uid"] = userInfo.uid;
        root["token"] = reply.token();
        root["host"] = reply.host();
		root["port"] = reply.port();
		// 文件服务器地址随登录回包下发：
		// 客户端拿它发起 FileTcpMgr 长连接，换 ResourceServer 地址只改本配置不用重编客户端
		auto& res_cfg = ConfigMgr::Inst();
		root["reshost"] = res_cfg["ResourceServer"]["Host"];
		root["resport"] = res_cfg["ResourceServer"]["Port"];
		// 补充下发用户资料：客户端 tcpmgr 解析登录响应时要用这些字段
		// 构建自己的 UserInfo（此前缺失导致自己的头像/昵称显示错误）
        root["name"] = userInfo.name;
        root["nick"] = userInfo.nick;
        root["icon"] = userInfo.icon;
        root["sex"] = userInfo.sex;
        std::string jsonstr = root.toStyledString();
        beast::ostream(connection->_response.body()) << jsonstr;
        return true;
        });

    RegGet("/hello", [](std::shared_ptr<HttpConnection> connection) {
        // 服务端控制台打印
        LLOG_INFO << "您好，Spring Boot！202412040110许磊" << std::endl;

        // 设置响应类型
        connection->_response.set(http::field::content_type, "text/plain");

        // 返回给浏览器
        beast::ostream(connection->_response.body()) << "您好，Spring Boot！202412040110许磊";

        return true;
        });
    RegGet("/ch2_3_war_exploded", [](std::shared_ptr<HttpConnection> connection) {
        // 服务端控制台打印
        LLOG_INFO << "202412040110许磊" << std::endl;

        // 设置响应类型
        connection->_response.set(http::field::content_type, "text/plain");

        // 返回给浏览器
        beast::ostream(connection->_response.body()) << "202412040110许磊";

        return true;
        });
}

// 析构函数：头文件已声明就必须有定义，否则链接报 LNK2019 无法解析的外部符号
LogicSystem::~LogicSystem() {
}

// 分发：按 URL 找到并执行对应处理函数
bool LogicSystem::HandleGet(std::string path, std::shared_ptr<HttpConnection> con) {
    if (_get_handlers.find(path) == _get_handlers.end()) {
        return false;   // find 返回 end() 表示从未注册 → 调用方返回 404
    }

    // 取出函数对象并调用，传入连接对象以便写入响应
    _get_handlers[path](con);
    return true;        // 调用方补 200 OK 并把响应发出去
}
bool LogicSystem::HandlePost(std::string path, std::shared_ptr<HttpConnection> con) {
    if (_post_handlers.find(path) == _post_handlers.end()) {
        return false;
    }

    _post_handlers[path](con);
    return true;
}

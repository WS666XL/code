# ChatServer —— IM 长连接聊天节点（单二进制，通过 -c chat1.ini / chat2.ini 启动 ChatServer1 / ChatServer2）
add_executable(ChatServer
    ChatServer.cpp
    CServer.cpp
    CSession.cpp
    ChatGrpcClient.cpp
    ChatServiceImpl.cpp
    LogicSystem.cpp
    MsgNode.cpp
    MysqlDao.cpp
    MysqlMgr.cpp
    RedisMgr.cpp
    ConfigMgr.cpp
    StatusGrpcClient.cpp
    UserMgr.cpp
    AsioIOServicePool.cpp
    DistLock.cpp
    utils.cpp)

add_proto_sources(ChatServer ${CMAKE_CURRENT_SOURCE_DIR})
config_server(ChatServer)

# 同步多节点配置文件到可执行文件同级目录
add_custom_command(TARGET ChatServer POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            ${CMAKE_CURRENT_SOURCE_DIR}/chat1.ini $<TARGET_FILE_DIR:ChatServer>/chat1.ini
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            ${CMAKE_CURRENT_SOURCE_DIR}/chat2.ini $<TARGET_FILE_DIR:ChatServer>/chat2.ini)

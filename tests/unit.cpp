#include "aof.hpp"
#include <gtest/gtest.h>
#include <fstream>

TEST(Resp, BinaryAndPipeline) {
    const std::string binary("x\0\r\ny", 5);
    const auto frame = resp::encode({"SET", "k", binary});
    resp::Args args;
    std::size_t used = 0;
    for (std::size_t i = 0; i < frame.size(); ++i) {
        EXPECT_EQ(resp::parse(std::string_view(frame).substr(0, i), args, used), resp::Status::incomplete);
    }
    ASSERT_EQ(resp::parse(frame + resp::encode({"GET","k"}), args, used), resp::Status::complete);
    EXPECT_EQ(used, frame.size());
    EXPECT_EQ(args.at(2), binary);
    EXPECT_EQ(resp::parse("*1\r\n$1\r\nx!!", args, used), resp::Status::invalid);
    EXPECT_EQ(resp::parse("*1\r\n$-1\r\n", args, used), resp::Status::invalid);
}

TEST(Store, StringsAndExpiry) {
    Store store;
    EXPECT_EQ(store.execute({"GET","x"}, 0).response, resp::nil);
    EXPECT_EQ(store.execute({"INCR","x"}, 0).response, ":1\r\n");
    EXPECT_EQ(store.execute({"EXPIRE","x","1"}, 0).response, ":1\r\n");
    EXPECT_EQ(store.execute({"INCR","x"}, 900).response, ":2\r\n");
    EXPECT_EQ(store.execute({"GET","x"}, 1000).response, resp::nil);
    store.execute({"SET","x","9223372036854775807"}, 1000);
    EXPECT_EQ(store.execute({"INCR","x"}, 1000).response[0], '-');
    store.execute({"SET","x","01"}, 1000);
    EXPECT_EQ(store.execute({"INCR","x"}, 1000).response[0], '-');
    store.execute({"EXPIRE","x","1"}, 1000);
    store.execute({"SET","x","new"}, 1500);
    EXPECT_EQ(store.execute({"GET","x"}, 2500).response, resp::bulk("new"));
    EXPECT_EQ(store.execute({"DEL","x","x","missing"}, 2500).response, ":1\r\n");
}

TEST(Store, ListsHashesAndWrongType) {
    Store store;
    EXPECT_EQ(store.execute({"LPUSH","list","first","second"}, 0).response, ":2\r\n");
    EXPECT_EQ(store.execute({"GET","list"}, 0).response.substr(0,10), "-WRONGTYPE");
    EXPECT_EQ(store.execute({"RPOP","list"}, 0).response, resp::bulk("first"));
    EXPECT_EQ(store.execute({"RPOP","list"}, 0).response, resp::bulk("second"));
    EXPECT_EQ(store.execute({"HSET","list","a","1","b","2","a","3"}, 0).response, ":2\r\n");
    EXPECT_EQ(store.execute({"HGET","list","a"}, 0).response, resp::bulk("3"));
    EXPECT_EQ(store.execute({"HGET","list","missing"}, 0).response, resp::nil);
    EXPECT_EQ(store.execute({"HSET","list","a"}, 0).response[0], '-');
}

TEST(Aof, ReplayHistoricalMutationsAndTrimTornTail) {
    char name[] = "/tmp/mini-aof-XXXXXX";
    const int file = ::mkstemp(name);
    ASSERT_GE(file, 0);
    ::close(file);
    struct Cleanup { const char* path; ~Cleanup() { ::unlink(path); } } cleanup{name};
    {
        Store store;
        Aof aof(name, true);
        aof.append(store.execute({"SET","counter","4"}, 0).log);
        aof.append(store.execute({"EXPIRE","counter","1"}, 0).log);
        aof.append(store.execute({"INCR","counter"}, 500).log);
        aof.append(store.execute({"INCR","counter"}, 1000).log);
        aof.append(store.execute({"SET","gone","data"}, 1000).log);
        aof.append(store.execute({"EXPIRE","gone","1"}, 1000).log);
    }
    { std::ofstream tail(name, std::ios::app); tail << "*3\r\n$3\r\nSET\r\n$3\r\n"; }
    {
        Store store;
        Aof aof(name, false);
        aof.load(store);
        EXPECT_EQ(store.execute({"GET","counter"}, 2500).response, resp::bulk("1"));
        auto expired = store.execute({"GET","gone"}, 2500);
        EXPECT_EQ(expired.response, resp::nil);
        aof.append(expired.log);
        aof.append(store.execute({"SET","after","repair"}, 2500).log);
    }
    Store restored;
    Aof aof(name, false);
    aof.load(restored);
    EXPECT_EQ(restored.execute({"GET","after"}, 2500).response, resp::bulk("repair"));
}

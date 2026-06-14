#pragma once

#include <vector>
#include <thread>
#include <queue>
#include <functional>
#include <mutex>
#include <condition_variable>
#include <memory>
#include <atomic>
#include <iostream>
#include <random>
#include "MessageQueue.h"

class ThreadPool{
    private:
        std::mt19937 mt;
        std::unique_ptr<MessageQueue<std::function<void()>> []> tasks;
        std::vector<std::thread> workers;
        void worker(int idx);
        std::mutex mtx;
        std::atomic<bool> stop{false};
        int get_random();

    public:
        explicit ThreadPool(size_t n = std::thread::hardware_concurrency() - 1);
        ~ThreadPool();

        void submit(std::function<void()> task);
};

using ThreadPoolPtr = std::shared_ptr<ThreadPool>;

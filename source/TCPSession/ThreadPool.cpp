#include "ThreadPool.h"
#include <chrono>

std::mutex rand_mut;

ThreadPool::ThreadPool(size_t n){
    try{
        workers.reserve(n);
        tasks = std::make_unique<MessageQueue<std::function<void()>> []>(n);
        for(size_t i = 0; i < n; i++){
            workers.emplace_back(std::thread{&ThreadPool::worker, this, i});
        }
    }
    catch(...){
        stop.store(true);
        
        for(auto& t : workers){
            if(t.joinable()){
                t.join();
            }
        }
        
        throw;
    }
}

int ThreadPool::get_random(){
    std::lock_guard<std::mutex> lck_guard(rand_mut);
    std::uniform_int_distribution<int> dist(0, std::thread::hardware_concurrency() - 1 - 1);
    return dist(mt);
}

void ThreadPool::worker(int idx){
    while(!stop.load(std::memory_order_acquire)){
        size_t visited = 0;
        int i = idx;
        auto task = tasks[i].pop(100);
        while(!task.has_value() || stop.load(std::memory_order_acquire)){
            i = get_random();
            task = tasks[i].try_pop();
            if(++visited == std::thread::hardware_concurrency() - 1){
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
                visited = 0;
                i = idx;
            }
        }
        if(task){
            try{
                task.value()();
            }
            catch(const std::exception& e){
                std::cerr << "[ERROR] Exception in ThreadPool worker " << idx << ": " << e.what() << std::endl;
            }
            catch(...){
                std::cerr << "[ERROR] Unknown exception in ThreadPool worker " << idx << std::endl;
            }
        }
    }
}

void ThreadPool::submit(std::function<void()> task){
    {
        std::lock_guard<std::mutex> lock(mtx);
        if(stop.load()){
            std::cerr << "[WARNING] Attempted to submit task to stopped ThreadPool" << std::endl;
            return;
        }
        int i;
        do{
            i = get_random();
        }
        while(!tasks[i].try_push(std::move(task)));
    }
}

ThreadPool::~ThreadPool(){
    stop.store(true, std::memory_order_release);
    for(auto& t : workers){
        if(t.joinable()){
            t.join();
        }
    }
}
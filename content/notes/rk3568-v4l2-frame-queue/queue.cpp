#include <condition_variable>
#include <iostream>
#include <mutex>
#include <queue>
#include <thread>

class FrameQueue {
    std::queue<int> q;
    std::mutex mtx;
    std::condition_variable cv;
    bool closed = false;

public:
    bool push(int id) {
        {
            std::lock_guard<std::mutex> lock(mtx);
            if (closed) return false;
            q.push(id);
            if (q.size() > 3) q.pop();
        }
        cv.notify_one();
        return true;
    }

    bool pop(int& id) {
        std::unique_lock<std::mutex> lock(mtx);
        cv.wait(lock, [this] { return closed || !q.empty(); });
        if (q.empty()) return false;
        id = q.front();
        q.pop();
        return true;
    }

    void close() {
        {
            std::lock_guard<std::mutex> lock(mtx);
            closed = true;
        }
        cv.notify_all();
    }
};

int main() {
    FrameQueue frames;
    for (int i = 1; i <= 5; ++i) frames.push(i);
    std::thread consumer([&frames] {
        int id;
        while (frames.pop(id)) std::cout << id << '\n';
    });
    frames.close();
    consumer.join();
}

#include <cstdio>
#include <chrono>
#include <thread>
#include <mutex>
#include <condition_variable>
#include <vector>

template <typename T>
class Channel {
    std::vector<T> buf;
    size_t capacity;
    size_t head = 0, tail = 0, count = 0;
    std::mutex mtx;
    std::condition_variable notFull, notEmpty;
public:
    Channel(size_t cap) : capacity(cap), buf(cap) {}

    void Send(T val) {
        std::unique_lock<std::mutex> lock(mtx);
        while (count == capacity) {
            notFull.wait(lock);
        }
        buf[tail] = val;
        tail = (tail + 1) % capacity;
        count++;
        notEmpty.notify_one();
    }

    T Receive() {
        std::unique_lock<std::mutex> lock(mtx);
        while (count == 0) {
            notEmpty.wait(lock);
        }
        T val = buf[head];
        head = (head + 1) % capacity;
        count--;
        notFull.notify_one();
        return val;
    }
};

int main() {
    int n = 1000000;
    Channel<int> ch(1024);
    Channel<int> done(1);

    auto t0 = std::chrono::high_resolution_clock::now();

    std::thread prod([&]() {
        for (int i = 1; i <= n; i++) {
            ch.Send(i);
        }
        ch.Send(-1);
    });

    int total = 0;
    std::thread cons([&]() {
        int s = 0;
        int x = ch.Receive();
        while (x != -1) {
            s += (x & 1);
            x = ch.Receive();
        }
        total = s;
        done.Send(1);
    });

    done.Receive();
    prod.join();
    cons.join();

    auto t1 = std::chrono::high_resolution_clock::now();
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count();

    std::printf("Checksum: %d\n", total);
    std::printf("Time: %lld ms\n", (long long)ms);
    return 0;
}

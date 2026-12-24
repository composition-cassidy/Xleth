#pragma once
// Named shared memory on POSIX, used where Windows uses named file mappings
// (FrameOutput, NamedAudioRing, shm_helper). Header-only, no dependencies.
//
// /dev/shm is shared by every user of the machine, so unlike a Windows session
// namespace the name proves nothing about who made the object:
//   - create() never adopts an existing object (O_EXCL) and makes it 0600;
//   - open() accepts only an object owned by this user, and never maps past its
//     real size (touching pages beyond the end is a SIGBUS).
#ifndef _WIN32

#include <cerrno>
#include <cstddef>
#include <mutex>
#include <set>
#include <string>

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace xleth::platform {

class PosixShm
{
public:
    PosixShm() = default;
    PosixShm(const PosixShm&) = delete;
    PosixShm& operator=(const PosixShm&) = delete;
    ~PosixShm() { close(); }

    // "Local\\Foo Bar" → "/Local_Foo_Bar"
    static std::string objectName(const std::string& name)
    {
        std::string out = "/";
        for (const char c : name)
        {
            const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
                         || (c >= '0' && c <= '9') || c == '-' || c == '_';
            out.push_back(ok ? c : '_');
        }
        if (out.size() > 250) out.resize(250);
        return out;
    }

    // 0 on success, else errno. The object is zero-filled and unlinked by close().
    int create(const std::string& name, std::size_t bytes)
    {
        close();
        const std::string object = objectName(name);
        int fd = ::shm_open(object.c_str(), O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        if (fd < 0 && errno == EEXIST)
        {
            // Left behind by a crashed engine. Unlinking only works on our own
            // object (/dev/shm is sticky); someone else's makes this fail.
            if (::shm_unlink(object.c_str()) != 0) return errno;
            fd = ::shm_open(object.c_str(), O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        }
        if (fd < 0) return errno;

        // posix_fallocate, not ftruncate: a full /dev/shm is an error here
        // instead of a SIGBUS on first write.
        int err = ::posix_fallocate(fd, 0, static_cast<off_t>(bytes));
        if (err == 0) err = map(fd, bytes);
        ::close(fd);
        if (err != 0) { ::shm_unlink(object.c_str()); return err; }
        ownedObject_ = object;
        std::lock_guard<std::mutex> lock(owned().mutex);
        owned().names.insert(object);
        return 0;
    }

    // Maps the first `bytes` of an existing object; 0 = all of it.
    int open(const std::string& name, std::size_t bytes)
    {
        close();
        const int fd = ::shm_open(objectName(name).c_str(), O_RDWR | O_CLOEXEC, 0);
        if (fd < 0) return errno;
        struct stat st {};
        int err = ::fstat(fd, &st) != 0 ? errno : 0;
        if (err == 0 && st.st_uid != ::geteuid()) err = EACCES;
        if (err == 0 && bytes == 0) bytes = static_cast<std::size_t>(st.st_size);
        if (err == 0 && (bytes == 0 || static_cast<std::size_t>(st.st_size) < bytes)) err = EINVAL;
        if (err == 0) err = map(fd, bytes);
        ::close(fd);
        return err;
    }

    void close()
    {
        if (data_ != nullptr) ::munmap(data_, size_);
        if (!ownedObject_.empty())
        {
            ::shm_unlink(ownedObject_.c_str());
            std::lock_guard<std::mutex> lock(owned().mutex);
            owned().names.erase(ownedObject_);
        }
        data_ = nullptr;
        size_ = 0;
        ownedObject_.clear();
    }

    // For a process that ends without close(): Windows drops a mapping with its last
    // user, a POSIX name stays (and keeps its memory) until someone unlinks it. The
    // mappings themselves stay valid, other threads may still be writing to them.
    static void unlinkOwned()
    {
        std::unique_lock<std::mutex> lock(owned().mutex, std::try_to_lock);
        if (!lock.owns_lock()) return;
        for (const std::string& name : owned().names) ::shm_unlink(name.c_str());
        owned().names.clear();
    }

    void*       data() const { return data_; }
    std::size_t size() const { return size_; }

private:
    struct Owned { std::mutex mutex; std::set<std::string> names; };
    // Never destroyed: globals that own a PosixShm may outlive any static here.
    static Owned& owned() { static Owned* const o = new Owned; return *o; }

    int map(int fd, std::size_t bytes)
    {
        void* p = ::mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (p == MAP_FAILED) return errno;
        data_ = p;
        size_ = bytes;
        return 0;
    }

    void*       data_ = nullptr;
    std::size_t size_ = 0;
    std::string ownedObject_;   // set for the creator only
};

} // namespace xleth::platform

#endif // !_WIN32

#include <gyldan/mapped/mapped.h>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <thread>
namespace m = gyldan::mapped;
namespace g = gyldan::generations;
namespace b = gyldan::base;
namespace c = gyldan::catalog;
namespace f = gyldan::files;
using Space = m::SegmentFiles<>;

static b::Uuid uuid(std::uint64_t value) {
    b::Uuid::Bytes bytes{};
    bytes[15] = static_cast<std::uint8_t>(value);
    return b::Uuid::from_bytes(bytes);
}

static m::UnitSpec spec() {
    return {{c::DatabaseStem::from_text("mapped"),
             {c::DatabaseId::from_uuid(uuid(1)), c::UnitId::from_uuid(uuid(1)), {}}},
            c::WorkingSetId::from_uuid(uuid(2)),
            m::Tier::of(1),
            m::SegmentSize::smallest()};
}

struct Word {
    b::Fixed<b::WireU64> value{};
    inline static unsigned constructions = 0;

    Word() {
        ++constructions;
    }

    Word(const Word &) = delete;
    Word(Word &&) = delete;
};

static_assert(b::StoreObject<Word>);

static f::FileName marker(std::string_view name) {
    return f::FileName::from_native(std::string(name));
}

static bool exists(f::DiskFolders::folder &folder, std::string_view name) {
    try {
        auto file = folder.open(marker(name), {f::FileAccess::read_only});
        return !file.length().is_zero();
    } catch (const f::NotFound &) {
        return false;
    }
}

static void signal(f::DiskFolders::folder &folder, std::string_view name) {
    folder.create(marker(name), [](auto &file) { file.append(b::Bytes{1}); });
}

static bool wait_for_signal(f::DiskFolders::folder &folder, std::string_view name) {
    using namespace std::chrono_literals;
    const auto deadline = std::chrono::steady_clock::now() + 30s;
    while (!exists(folder, name)) {
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        std::this_thread::sleep_for(1ms);
    }
    return true;
}

static int seal_process(f::DiskFolders::folder &folder, std::string_view mode) {
    const auto unit = spec();
    const auto lock_name = [&](c::LockPurpose purpose) {
        return f::LockName<f::DiskFolders::folder>(
            folder,
            marker(c::lock_file_of(unit.naming.handle.database, unit.naming.handle.unit, purpose)
                       .text()));
    };
    using Lock = f::DiskFolders::folder::lock;
    const auto writer_name = lock_name(c::LockPurpose::writer);
    const auto seal_name = lock_name(c::LockPurpose::seal_job);
    if (mode == "seal-worker") {
        auto space = Space::open(folder, unit, m::Access::writer);
        {
            Lock held(writer_name);
            g::Writer<Space, Lock> writer(space, held, unit.capacity);
            auto tx = writer.begin();
            tx.allocate(b::ByteCount::bytes(50000), b::Alignment::word());
            tx.allocate(b::ByteCount::bytes(50000), b::Alignment::word());
            tx.publish();
        }
        Lock held(seal_name);
        signal(folder, "seal-job-held");
        if (!wait_for_signal(folder, "seal-writer-published")) {
            return 21;
        }
        return space.seal_next().progress == m::SealProgress::completed ? 0 : 22;
    }
    if (mode == "seal-contender" && !wait_for_signal(folder, "seal-job-held")) {
        return 23;
    }
    Lock held(writer_name);
    auto space = Space::open(folder, unit, m::Access::writer);
    g::Writer<Space, Lock> writer(space, held, unit.capacity);
    if (mode == "seal-contender") {
        try {
            Lock unexpected(seal_name);
            return 24;
        } catch (const f::LockBusy &) {
            // Maintenance drops its attempt. The ordinary writer can publish
            // under writer authority while another process holds the seal lease.
        }
        auto tx = writer.begin();
        auto word = tx.create<Word>();
        word.address->value = std::uint64_t{73};
        tx.set_root(g::RootSlot::at(0), word.pointer);
        tx.publish();
        signal(folder, "seal-writer-published");
        return 0;
    }
    Lock seal_held(seal_name);
    const auto snapshot = writer.latest();
    const auto word = snapshot.root<Word>(g::RootSlot::at(0));
    return !word.is_null() && word->value.value() == 73 &&
                   space.check_seal(m::SegmentNumber::first()) == m::SealCheck::matches &&
                   space.sealed_by(m::SegmentNumber::first()) == g::GenerationNumber::first().next()
               ? 0
               : 25;
}

int main(int argc, char **argv) {
    if (argc != 3) {
        return 2;
    }
    try {
        const std::string mode(argv[1]);
        f::DiskFolders folders;
        auto folder = folders.open(f::FolderPath::from_native(std::filesystem::path(argv[2])));
        if (mode.starts_with("seal-")) {
            return seal_process(folder, mode);
        }
        const bool racing = mode == "race-create-a" || mode == "race-create-b";
        if (mode == "create" || racing) {
            const auto racer = mode.ends_with("-a") ? "a" : "b";
            if (racing) {
                signal(folder, std::string("ready-") + racer);
                const auto other = mode.ends_with("-a") ? "ready-b" : "ready-a";
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
                while (!exists(folder, other)) {
                    if (std::chrono::steady_clock::now() >= deadline) {
                        return 12;
                    }
                    std::this_thread::yield();
                }
            }
            try {
                auto space = Space::create_unit(folder, spec());
                space.record_boot();
                space.prepare_through(m::SegmentNumber::at(4));
                if (racing) {
                    signal(folder, std::string("winner-") + racer);
                }
            } catch (const m::DatabaseRefused &error) {
                if (!racing || error.reason() != m::Refusal::already_there) {
                    throw;
                }
                signal(folder, std::string("loser-") + racer);
            }
            return 0;
        }
        if (mode == "cleanup") {
            for (const auto &name : folder.entries()) {
                folder.remove(name);
            }
            return 0;
        }
        if (mode == "inspect-race") {
            const auto winners =
                unsigned(exists(folder, "winner-a")) + unsigned(exists(folder, "winner-b"));
            const auto losers =
                unsigned(exists(folder, "loser-a")) + unsigned(exists(folder, "loser-b"));
            auto space = Space::open(folder, spec());
            return winners == 1 && losers == 1 && folder.leftovers().empty() ? 0 : 13;
        }
        if (mode == "reader") {
            auto space = Space::open(folder, spec());
            signal(folder, "reader-ready");
            auto last = g::GenerationNumber::first();
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
            while (std::chrono::steady_clock::now() < deadline) {
                auto snapshot = g::Snapshot<Space>::latest(space);
                if (snapshot.generation() < last) {
                    return 4;
                }
                auto root = snapshot.root<Word>(g::RootSlot::at(0));
                if (!root.is_null() &&
                    root->value.value() != b::NumberAccess::raw(snapshot.generation()) - 1) {
                    return 5;
                }
                if (Word::constructions != 0) {
                    return 15;
                }
                last = snapshot.generation();
                if (exists(folder, "writer-done")) {
                    auto final = g::Snapshot<Space>::latest(space);
                    if (b::NumberAccess::raw(final.generation()) != 51) {
                        return 6;
                    }
                    return 0;
                }
                std::this_thread::yield();
            }
            return 7;
        }
        auto space = Space::open(folder, spec(), m::Access::writer);
        using Lock = f::DiskFolders::folder::lock;
        Lock lock(f::LockName<f::DiskFolders::folder>(
            folder,
            marker(
                c::lock_file_of(spec().naming.handle.database, spec().naming.handle.unit).text())));
        g::Writer<Space, Lock> writer(space, lock, spec().capacity);
        if (mode == "writer") {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
            while (!exists(folder, "reader-ready")) {
                if (std::chrono::steady_clock::now() >= deadline) {
                    return 8;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            for (std::uint64_t i = 1; i <= 50; ++i) {
                auto tx = writer.begin();
                auto word = tx.create<Word>();
                word.address->value = i;
                tx.set_root(g::RootSlot::at(0), word.pointer);
                tx.publish();
                std::this_thread::yield();
            }
            signal(folder, "writer-done");
            return 0;
        }
        if (mode == "die-before" || mode == "die-after") {
            auto tx = writer.begin();
            tx.allocate(b::ByteCount::bytes(50000), b::Alignment::word());
            tx.allocate(b::ByteCount::bytes(50000), b::Alignment::word());
            auto word = tx.create<Word>();
            word.address->value = std::uint64_t{99};
            tx.set_root(g::RootSlot::at(0), word.pointer);
            if (mode == "die-after") {
                tx.publish();
            }
            std::_Exit(91);
        }
        if (mode == "inspect-before" || mode == "inspect-after") {
            const auto snapshot = writer.latest();
            if (b::NumberAccess::raw(snapshot.generation()) !=
                (mode == "inspect-before" ? 1U : 2U)) {
                return 9;
            }
            if (mode == "inspect-before") {
                auto tx = writer.begin();
                const auto first = tx.allocate(b::ByteCount::bytes(50000), b::Alignment::word());
                if (first.pointer.segment() != m::SegmentNumber::first() ||
                    b::NumberAccess::raw(first.pointer.offset()) != 4160) {
                    return 10;
                }
                const auto second = tx.allocate(b::ByteCount::bytes(50000), b::Alignment::word());
                if (second.pointer.segment() != m::SegmentNumber::at(2) ||
                    b::NumberAccess::raw(second.pointer.offset()) != 4160) {
                    return 14;
                }
            } else if (snapshot.root<Word>(g::RootSlot::at(0))->value.value() != 99) {
                return 11;
            }
            return 0;
        }
        return 3;
    } catch (const m::DatabaseRefused &error) {
        std::cerr << argv[1] << ": " << error.what() << " (reason "
                  << static_cast<int>(error.reason()) << ")\n";
        return 20;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 20;
    }
}

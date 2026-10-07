#include "axiom/backup.h"
#include "axiom/db.h"
#include <charconv>
#include <iostream>

namespace {
int Finish(const axiom::Status& status) {
    if (!status.ok()) std::cerr << status.ToString() << '\n';
    return status.ok() ? 0 : 1;
}
int Usage() {
    std::cerr << "Usage: axiom-tool backup DB REPOSITORY\n"
              << "       axiom-tool restore REPOSITORY ID DESTINATION\n"
              << "       axiom-tool verify-backup REPOSITORY ID\n"
              << "       axiom-tool list-backups REPOSITORY\n"
              << "       axiom-tool checkpoint DB DESTINATION\n"
              << "       axiom-tool verify CHECKPOINT\n"
              << "       axiom-tool get DB KEY\n"
              << "       axiom-tool put DB KEY VALUE\n"
              << "       axiom-tool scan DB [PREFIX]\n"
              << "       axiom-tool properties DB NAME\n";
    return 2;
}
}
int main(int argc, char** argv) {
    try {
        if (argc < 3) return Usage();
        const std::string command = argv[1];
        if (command == "verify" && argc == 3) return Finish(axiom::Checkpoint::Verify(argv[2]));
        if (command == "restore" || command == "verify-backup" || command == "list-backups") {
            if ((command == "restore" && argc != 5) || (command == "verify-backup" && argc != 4) ||
                (command == "list-backups" && argc != 3)) return Usage();
            uint64_t id = 0;
            if (command != "list-backups") {
                const std::string text = argv[3];
                const auto parsed = std::from_chars(text.data(), text.data() + text.size(), id);
                if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() || !id)
                    return Finish(axiom::Status::InvalidArgument("backup id must be a positive integer"));
            }
            std::unique_ptr<axiom::BackupEngine> repository;
            auto status = axiom::BackupEngine::Open(argv[2], &repository); if (!status.ok()) return Finish(status);
            if (command == "restore") return Finish(repository->RestoreDBFromBackup(id, argv[4]));
            if (command == "verify-backup") return Finish(repository->VerifyBackup(id));
            std::vector<axiom::BackupInfo> backups;
            status = repository->GetBackupInfo(&backups); if (!status.ok()) return Finish(status);
            for (const auto& backup : backups)
                std::cout << backup.id << " files=" << backup.files << " bytes=" << backup.bytes << '\n';
            return 0;
        }
        if (!((command == "backup" || command == "checkpoint" || command == "get" || command == "properties") && argc == 4) &&
            !(command == "put" && argc == 5) && !(command == "scan" && (argc == 3 || argc == 4))) return Usage();
        axiom::Options options;
        auto status = axiom::LoadOptions(argv[2], &options);
        if (!status.ok()) return Finish(status);
        options.create_if_missing = false; options.error_if_exists = false;
        std::unique_ptr<axiom::DB> db;
        status = axiom::DB::Open(options, argv[2], &db); if (!status.ok()) return Finish(status);
        if (command == "backup") {
            std::unique_ptr<axiom::BackupEngine> repository;
            status = axiom::BackupEngine::Open(argv[3], &repository);
            axiom::BackupCreateInfo info;
            if (status.ok()) status = repository->CreateNewBackup(*db, &info);
            if (status.ok()) std::cout << info.backup.id << " copied_bytes=" << info.copied_bytes
                << " reused_bytes=" << info.reused_bytes << " reused_files=" << info.reused_files << '\n';
        } else if (command == "checkpoint") status = db->CreateCheckpoint(argv[3]);
        else if (command == "get") {
            std::vector<uint8_t> value; status = db->Get({}, argv[3], &value);
            if (status.ok()) { std::cout.write(reinterpret_cast<const char*>(value.data()), value.size()); std::cout << '\n'; }
        } else if (command == "put") status = db->Put({}, argv[3], argv[4]);
        else if (command == "scan") {
            axiom::ReadOptions read; read.prefix_same_as_start = argc == 4;
            auto iterator = db->NewIterator(read);
            if (argc == 4) iterator->Seek(argv[3]); else iterator->SeekToFirst();
            for (; iterator->Valid(); iterator->Next())
                std::cout << iterator->key().ToString() << '\t' << iterator->value().ToString() << '\n';
            status = iterator->status();
        } else {
            uint64_t value = 0;
            if (db->GetIntProperty(argv[3], &value)) std::cout << value << '\n';
            else status = axiom::Status::NotFound("unknown or unavailable property");
        }
        const auto closed = db->Close();
        return Finish(status.ok() ? closed : status);
    } catch (const std::exception& error) {
        return Finish(axiom::Status::IOError(error.what()));
    }
}

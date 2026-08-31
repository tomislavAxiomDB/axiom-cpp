//
//  client.h
//  YCSB-cpp
//
//  Copyright (c) 2020 Youngjae Lee <ls4154.lee@gmail.com>.
//  Copyright (c) 2014 Jinglei Ren <jinglei@ren.systems>.
//

#ifndef YCSB_C_CLIENT_H_
#define YCSB_C_CLIENT_H_

#include <cstdint>
#include <cstdio>
#include <iostream>
#include <string>

#if defined(__linux__)
#include <pthread.h>
#include <sys/prctl.h>
#include <unistd.h>
#endif

#include "db.h"
#include "core_workload.h"
#include "utils/countdown_latch.h"
#include "utils/rate_limit.h"
#include "utils/utils.h"

namespace ycsbc {

inline void NameThreadStackForMemoryLedger() noexcept {
#if defined(__linux__)
#ifndef PR_SET_VMA
#define PR_SET_VMA 0x53564d41
#endif
#ifndef PR_SET_VMA_ANON_NAME
#define PR_SET_VMA_ANON_NAME 0
#endif
  volatile std::uint8_t marker = 0;
  const auto target = reinterpret_cast<std::uintptr_t>(&marker);
  std::FILE *maps = std::fopen("/proc/self/maps", "re");
  if (maps == nullptr) return;
  char line[512];
  while (std::fgets(line, sizeof(line), maps) != nullptr) {
    unsigned long long start = 0;
    unsigned long long end = 0;
    char permissions[5]{};
    if (std::sscanf(line, "%llx-%llx %4s", &start, &end, permissions) != 3)
      continue;
    if (target < start || target >= end) continue;
    (void)::prctl(PR_SET_VMA, PR_SET_VMA_ANON_NAME,
                  static_cast<std::uintptr_t>(start),
                  static_cast<std::size_t>(end - start),
                  "ycsb-thread-stack");
    break;
  }
  std::fclose(maps);
#endif
}

inline uint64_t ClientThread(ycsbc::DB *db, ycsbc::CoreWorkload *wl,
                             const uint64_t num_ops, bool is_loading,
                             bool init_db, bool cleanup_db,
                             utils::CountDownLatch *latch,
                             utils::RateLimiter *rlim) {

  NameThreadStackForMemoryLedger();

  try {
    if (init_db) {
      db->Init();
    }

    uint64_t ops = 0;
    for (uint64_t i = 0; i < num_ops; ++i) {
      if (rlim) {
        rlim->Consume(1);
      }

      if (is_loading) {
        wl->DoInsert(*db);
      } else {
        wl->DoTransaction(*db);
      }
      ops++;
    }

    if (cleanup_db) {
      db->Cleanup();
    }

    latch->CountDown();
    return ops;
  } catch (const utils::Exception &e) {
    std::cerr << "Caught exception: " << e.what() << std::endl;
    exit(1);
  }
}

} // ycsbc

#endif // YCSB_C_CLIENT_H_

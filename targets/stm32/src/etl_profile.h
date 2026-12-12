#ifndef ETL_PROFILE_H
#define ETL_PROFILE_H

//------------------------------------------------------------------------------
// ETL profile for hello_rtos and the host tests.
//
// ETL picks this file up through the include path (targets/stm32/src/) before it chooses
// its own defaults. The same profile is used for the firmware and the host
// build so the code under test is the code that ships.
//
//   * ETL_NO_STL       - no <vector>/<string>; every ETL container is fixed-size.
//   * ETL_TARGET_OS_NONE - no threads, mutexes or clocks from the host OS.
//   * ETL_NO_CHECKS    - firmware only: ETL's runtime asserts compile out, which
//                        saves flash. The host tests define ETL_PROFILE_KEEP_CHECKS
//                        so every ETL precondition still fires there.
//------------------------------------------------------------------------------

#define ETL_TARGET_DEVICE_GENERIC
#define ETL_TARGET_OS_NONE
#define ETL_NO_STL

#if !defined(ETL_PROFILE_KEEP_CHECKS)
#define ETL_NO_CHECKS
#endif

#endif // ETL_PROFILE_H

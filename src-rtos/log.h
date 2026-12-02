#ifndef LOG_H
#define LOG_H

/**
 * @brief Serialized console output shared by every process.
 *
 * One mutex guards stdout so printf() calls from different scmRTOS processes
 * never splice their lines. Callers just format a line; locking is internal.
 */
class Log {
public:
    /**
     * @brief Print one formatted line to the console under the shared mutex.
     * @param[in] fmt  printf format string.
     * @param[in] ...  Format arguments.
     */
    static void printf(const char* fmt, ...)
        __attribute__((format(printf, 1, 2)));
};

#endif

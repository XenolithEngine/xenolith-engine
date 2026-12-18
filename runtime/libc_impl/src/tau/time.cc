// Sleeping on Tau goes through libtau and tau.timer@1 (sprt_tau.h); every clock is the
// counter since boot, local time is UTC.

#include <time.h>
#include <errno.h>

#include "../../include/__impl_libc.h"
#include <sprt/c/cross/tau_sprt/sprt_tau.h>

namespace {

char standardZone[] = "UTC";
char daylightZone[] = "UTC";

} // namespace

extern "C" {
int daylight = 0;
long timezone = 0;
SPRT_API char *tzname[2] = {standardZone, daylightZone};
}

namespace sprt {

__SPRT_C_FUNC void tzset(void) __SPRT_NOEXCEPT {
	daylight = 0;
	timezone = 0;
	tzname[0] = standardZone;
	tzname[1] = daylightZone;
}

__SPRT_C_FUNC time_t timegm(struct tm *value) __SPRT_NOEXCEPT {
	if (!value) {
		errno = EINVAL;
		return -1;
	}

	// Normalize the month before counting Gregorian days in March-based 400-year cycles.
	int64_t year = int64_t(value->tm_year) + 1900 + value->tm_mon / 12;
	int month = value->tm_mon % 12;
	if (month < 0) {
		month += 12;
		--year;
	}
	year -= month < 2;
	int64_t era = (year >= 0 ? year : year - 399) / 400;
	int64_t yearOfEra = year - era * 400;
	int marchMonth = month < 2 ? month + 10 : month - 2;
	int64_t days = era * 146097 + yearOfEra * 365 + yearOfEra / 4 - yearOfEra / 100
			+ (153 * marchMonth + 2) / 5 + int64_t(value->tm_mday) - 1 - 719468;
	time_t seconds = ((days * 24 + value->tm_hour) * 60 + value->tm_min) * 60 + value->tm_sec;
	return gmtime_r(&seconds, value) ? seconds : -1;
}


static constexpr long long TAU_NS_PER_SEC = 1'000'000'000LL;

static bool __tau_valid(const struct __SPRT_TIMESPEC_NAME *req) {
	return req->tv_sec >= 0 && req->tv_nsec >= 0 && req->tv_nsec < TAU_NS_PER_SEC;
}

__SPRT_C_FUNC int nanosleep(const struct __SPRT_TIMESPEC_NAME *req, struct __SPRT_TIMESPEC_NAME *rem) __SPRT_NOEXCEPT {
	if (!req) {
		__sprt_errno = EFAULT;
		return -1;
	}
	if (!__tau_valid(req)) {
		__sprt_errno = EINVAL;
		return -1;
	}
	__sprt_tau_sleep_ns((unsigned long long)req->tv_sec * TAU_NS_PER_SEC + (unsigned long long)req->tv_nsec);
	if (rem) {
		rem->tv_sec = 0;
		rem->tv_nsec = 0;
	}
	return 0;
}

__SPRT_C_FUNC int clock_nanosleep(__SPRT_ID(clockid_t), int flags, const struct __SPRT_TIMESPEC_NAME *req,
		struct __SPRT_TIMESPEC_NAME *rem) __SPRT_NOEXCEPT {
	if (!req) {
		return EFAULT; // reported through the return value
	}
	if (!__tau_valid(req)) {
		return EINVAL;
	}
	unsigned long long ns = (unsigned long long)req->tv_sec * TAU_NS_PER_SEC + (unsigned long long)req->tv_nsec;
	if (flags & __SPRT_TIMER_ABSTIME) {
		unsigned long long now = __sprt_tau_clock_ns();
		ns = ns > now ? ns - now : 0;
	}
	if (ns) {
		__sprt_tau_sleep_ns(ns);
	}
	if (rem && !(flags & __SPRT_TIMER_ABSTIME)) {
		rem->tv_sec = 0;
		rem->tv_nsec = 0;
	}
	return 0;
}

__SPRT_C_FUNC int clock_getcpuclockid(__SPRT_ID(pid_t), __SPRT_ID(clockid_t) *) __SPRT_NOEXCEPT { return ENOSYS; }

__SPRT_C_FUNC struct tm *localtime_r(const time_t *__restrict t, struct tm *__restrict tm) __SPRT_NOEXCEPT {
	if (gmtime_r(t, tm)) {
		tm->tm_usec = 0;
		tm->tm_gmtoff = 0;
		tm->tm_isdst = 0;
		tm->tm_gmt_type = __sprt_gmt_local;
		tm->tm_zone = __utc;
		return tm;
	}
	return nullptr;
}

} // namespace sprt

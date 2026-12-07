#ifndef __CLIENT_TIMER_H__
#define __CLIENT_TIMER_H__

#include <chrono>

using namespace std::chrono;

class ClientTimer {
public:
	duration<double, std::micro> sum;
	duration<double, std::micro> max;
	duration<double, std::micro> min;
	int op_count;

	time_point<std::chrono::steady_clock> start_time;
	duration<double, std::micro> elapsed_time;

	ClientTimer();
	void Start();
	void End();
	void EndAndMerge();
	void Merge1();			// count the last End() as one operation
	void Merge(const ClientTimer &timer);
	void PrintStats();
};

#endif // end of #ifndef __CLIENT_TIMER_H__

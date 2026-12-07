#include <iomanip>
#include <iostream>

#include "ClientTimer.h"

ClientTimer::ClientTimer() {
	sum = duration<double, std::micro>(0);
	max = duration<double, std::micro>(0);
	min = duration<double, std::micro>(9999999999.9f);
	op_count = 0;
	elapsed_time = duration<double, std::micro>(0);
}

void ClientTimer::Start() {
	start_time = steady_clock::now();
}

void ClientTimer::End() {
	auto end_time = steady_clock::now();
	elapsed_time = (end_time - start_time);
}

void ClientTimer::EndAndMerge() {
	End();
	Merge1();
}

void ClientTimer::Merge1() {
	op_count++;
	sum += elapsed_time;
	if (elapsed_time < min) {
		min = elapsed_time;
	}
	if (elapsed_time > max) {
		max = elapsed_time;
	}
}

void ClientTimer::Merge(const ClientTimer &timer) {
	sum += timer.sum;
	op_count += timer.op_count;
	if (timer.min < min) {
		min = timer.min;
	}
	if (timer.max > max) {
		max = timer.max;
	}
}

// Same columns as the original factory client:
// mean latency (us), min (us), max (us), throughput (ops/s)
void ClientTimer::PrintStats() {
	std::cout << std::fixed << std::setprecision(3);
	std::cout << (op_count ? sum.count() / op_count : 0.0) << "\t";
	std::cout << (op_count ? min.count() : 0.0) << "\t";
	std::cout << max.count() << "\t";
	std::cout << (elapsed_time.count() > 0 ? op_count / elapsed_time.count() * 1000000.0 : 0.0)
		<< std::endl;
}

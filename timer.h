#pragma once

#include <chrono>


class Timer
{
public:
	Timer() noexcept
	{
		last = std::chrono::steady_clock::now();
	}
	float Mark() noexcept
	{
		const auto old = last;
		last = std::chrono::steady_clock::now();
		const std::chrono::duration<float, std::milli> timeElapsed = last - old;
		return timeElapsed.count();
	}
private:
	std::chrono::steady_clock::time_point last;
};
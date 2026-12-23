#pragma once

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace gbe {

	// Counts the work of one load and tells the console how much there is and how far it has got.
	// Whoever knows how many items a load has calls Begin with that number; whatever creates the items calls Advance;
	// End (or the Scope) closes it. Advance does nothing while no load is being counted, so the code that creates the
	// items needs no idea who is loading.
	//
	//   [Loading] Scene Main.ascene: 412 objects and components to load
	//   [Loading] Scene Main.ascene: 42/412 (10%)
	//   ...
	//   [Loading] Scene Main.ascene: loaded 412 objects and components in 1.24 s
	//
	// A line is printed each time another tenth of the total is passed. Main thread only. Loads can nest: Advance counts
	// for the innermost one.
	class LoadProgress {
	public:
		// total 0 = not known: only the start and the end are printed.
		static void Begin(std::string what, std::size_t total, std::string unit = "items")
		{
			Session session;
			session.what = std::move(what);
			session.unit = std::move(unit);
			session.total = total;
			session.start = Clock::now();

			if (total > 0) {
				std::cout << "[Loading] " << session.what << ": " << total << " " << session.unit << " to load" << std::endl;
			}
			else {
				std::cout << "[Loading] " << session.what << ": loading" << std::endl;
			}
			s_Stack.push_back(std::move(session));
		}

		static void Advance(std::size_t count = 1)
		{
			if (s_Stack.empty()) return;

			Session& session = s_Stack.back();
			session.done += count;
			if (session.total == 0) return;

			// Past the total (the load made more than it said it would) still reads as 100 percent
			const std::size_t shown = std::min(session.done, session.total);
			const std::size_t tenth = shown * 10 / session.total;
			if (tenth > session.lastTenth) {
				session.lastTenth = tenth;
				std::cout << "[Loading] " << session.what << ": " << shown << "/" << session.total
					<< " (" << shown * 100 / session.total << "%)" << std::endl;
			}
		}

		static void End()
		{
			if (s_Stack.empty()) return;

			const Session session = std::move(s_Stack.back());
			s_Stack.pop_back();

			const double seconds = std::chrono::duration<double>(Clock::now() - session.start).count();
			std::cout << "[Loading] " << session.what << ": loaded " << session.done << " " << session.unit;
			if (session.total > 0 && session.done != session.total) std::cout << " (expected " << session.total << ")";
			char text[32];
			std::snprintf(text, sizeof text, "%.2f", seconds); // not through the stream: its precision is everyone's
			std::cout << " in " << text << " s" << std::endl;
		}

		static bool IsActive() { return !s_Stack.empty(); }

		// Begin now, End when it goes out of scope, however the load ends
		class Scope {
		public:
			Scope(std::string what, std::size_t total, std::string unit = "items") { Begin(std::move(what), total, std::move(unit)); }
			~Scope() { End(); }
			Scope(const Scope&) = delete;
			Scope& operator=(const Scope&) = delete;
		};

	private:
		using Clock = std::chrono::steady_clock;

		struct Session {
			std::string what;
			std::string unit;
			std::size_t total = 0;
			std::size_t done = 0;
			std::size_t lastTenth = 0;
			Clock::time_point start;
		};

		inline static std::vector<Session> s_Stack;
	};

}

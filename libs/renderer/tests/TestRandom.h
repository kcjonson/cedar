#pragma once

#include <cstdint>
#include <random>

namespace cedar::testing {

	// A seeded stream of draws for tests that want varied, repeatable inputs.
	class Random {
	  public:
		explicit Random(uint32_t seed)
			: engine(seed) {}

		uint32_t nextUInt32() { return static_cast<uint32_t>(engine()); }

		float nextFloat() { return static_cast<float>(nextUInt32() >> 8) * 0x1p-24F; }

	  private:
		std::mt19937 engine;
	};

} // namespace cedar::testing

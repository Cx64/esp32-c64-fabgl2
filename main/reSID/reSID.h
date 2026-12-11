/*
	Arduino SID
	Copyright (c) 2015 Frank Bösing
	This library is free software: you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation, either version 3 of the License, or
	(at your option) any later version.
	This library is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
	GNU General Public License for more details.
	You should have received a copy of the GNU General Public License
	along with this library.  If not, see <http://www.gnu.org/licenses/>.

	Diese Bibliothek ist freie Software: Sie können es unter den Bedingungen
	der GNU General Public License, wie von der Free Software Foundation,
	Version 3 der Lizenz oder (nach Ihrer Wahl) jeder neueren
	veröffentlichten Version, weiterverbreiten und/oder modifizieren.
	Diese Bibliothek wird in der Hoffnung, dass es nützlich sein wird, aber
	OHNE JEDE GEWÄHRLEISTUNG, bereitgestellt; sogar ohne die implizite
	Gewährleistung der MARKTFÄHIGKEIT oder EIGNUNG FÜR EINEN BESTIMMTEN ZWECK.
	Siehe die GNU General Public License für weitere Details.
	Sie sollten eine Kopie der GNU General Public License zusammen mit diesem
	Programm erhalten haben. Wenn nicht, siehe <http://www.gnu.org/licenses/>.

 */
#include "reSID/sid.h"
#include <stdint.h>
#include <string.h>

#ifndef play_sid_h_
#define play_sid_h_


class AudioPlaySID
{
public:
	AudioPlaySID(void) { begin(); }
	void begin(void);
	void setSampleParameters(float clockfreq, float samplerate);
	inline void setreg(int ofs, int val) {
		const uint8_t r = (uint8_t)(ofs & 0x1F);
		const uint8_t v = (uint8_t)val;
		__atomic_store_n(&regs[r], v, __ATOMIC_RELAXED);
		__atomic_store_n(&lastBusValue, v, __ATOMIC_RELAXED);
		pushCmd(r, v);
	}
	inline uint8_t getreg(int ofs) const {
		const uint8_t r = (uint8_t)(ofs & 0x1F);
		if (r == 0x19 || r == 0x1A) return 0xFF;
		if (r == 0x1B) return __atomic_load_n(&cachedOsc3, __ATOMIC_RELAXED);
		if (r == 0x1C) return __atomic_load_n(&cachedEnv3, __ATOMIC_RELAXED);
		return __atomic_load_n(&lastBusValue, __ATOMIC_RELAXED);
	}
	inline void getRegs(uint8_t out[32]) const {
		for (int i = 0; i < 32; ++i) {
			out[i] = __atomic_load_n(&regs[i], __ATOMIC_RELAXED);
		}
	}
	void restoreRegs(const uint8_t in[32]);
	void setChipModel(bool use8580);
	inline bool isChipModel8580(void) const { return __atomic_load_n(&chip8580, __ATOMIC_RELAXED) != 0; }
	void reset(void);
	void stop(void);
	void update(void * stream, int len);	
	inline bool isPlaying(void) { return playing; }	
private:
	static constexpr uint32_t kCmdRingSize  = 512;
	static constexpr uint32_t kCmdRingMask  = kCmdRingSize - 1u;
	static constexpr uint8_t  kCmdReset     = 0xFE;
	static constexpr uint8_t  kCmdChipModel = 0xFD;

	struct SidCmd {
		uint8_t op;
		uint8_t val;
	};

	inline void pushCmd(uint8_t op, uint8_t val) {
		const uint32_t head = __atomic_load_n(&cmdHead, __ATOMIC_RELAXED);
		const uint32_t tail = __atomic_load_n(&cmdTail, __ATOMIC_ACQUIRE);
		if ((head - tail) >= kCmdRingSize) {
			__atomic_store_n(&ringOverflow, (uint8_t)1, __ATOMIC_RELEASE);
			return;
		}
		cmdRing[head & kCmdRingMask].op  = op;
		cmdRing[head & kCmdRingMask].val = val;
		__atomic_store_n(&cmdHead, head + 1u, __ATOMIC_RELEASE);
	}

	void flushCmdRing(void);

	cycle_count csdelta;
	volatile bool playing;
	uint8_t chip8580 = 0;
	uint8_t regs[32];
	SidCmd cmdRing[kCmdRingSize];
	uint32_t cmdHead = 0;
	uint32_t cmdTail = 0;
	uint8_t ringOverflow = 0;
	uint8_t cachedOsc3 = 0;
	uint8_t cachedEnv3 = 0;
	uint8_t lastBusValue = 0;
	SID sid;
	SID* sidptr;
};


#endif

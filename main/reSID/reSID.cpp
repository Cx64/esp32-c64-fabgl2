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
#include "reSID.h"
#include <math.h>

#define AUDIO_BLOCK_SAMPLES 443
#define SAMPLERATE 22050
#define CLOCKFREQ 985248

void AudioPlaySID::begin(void)
{
	sidptr = &sid;
	cmdHead = 0;
	cmdTail = 0;
	ringOverflow = 0;
	cachedOsc3 = 0;
	cachedEnv3 = 0;
	lastBusValue = 0;
	memset(regs, 0, sizeof(regs));
	sid.reset();
	setSampleParameters(CLOCKFREQ, SAMPLERATE);
	sid.set_chip_model(chip8580 ? MOS8580 : MOS6581);
	sid.enable_external_filter(false);
	playing = true;
}

void AudioPlaySID::setChipModel(bool use8580)
{
	__atomic_store_n(&chip8580, (uint8_t)(use8580 ? 1 : 0), __ATOMIC_RELAXED);
	pushCmd(kCmdChipModel, use8580 ? 1 : 0);
}

void AudioPlaySID::setSampleParameters(float clockfreq, float samplerate) {
	sid.set_sampling_parameters(clockfreq, SAMPLE_FAST, samplerate); 
	csdelta = round((float)clockfreq / ((float)samplerate / AUDIO_BLOCK_SAMPLES));
}

void AudioPlaySID::reset(void)
{
	for (int i = 0; i < 32; ++i) {
		__atomic_store_n(&regs[i], (uint8_t)0, __ATOMIC_RELAXED);
	}
	__atomic_store_n(&lastBusValue, (uint8_t)0, __ATOMIC_RELAXED);
	pushCmd(kCmdReset, 0);
}

void AudioPlaySID::restoreRegs(const uint8_t in[32])
{
	if (!in) {
		reset();
		return;
	}
	for (int i = 0; i < 32; ++i) {
		__atomic_store_n(&regs[i], in[i], __ATOMIC_RELAXED);
	}
	__atomic_store_n(&lastBusValue, in[24], __ATOMIC_RELAXED);
	pushCmd(kCmdReset, 0);
	for (int r = 0; r <= 24; ++r) {
		pushCmd((uint8_t)r, in[r]);
	}
}

void AudioPlaySID::flushCmdRing(void)
{
	if (__atomic_exchange_n(&ringOverflow, (uint8_t)0, __ATOMIC_ACQUIRE)) {
		const uint32_t head = __atomic_load_n(&cmdHead, __ATOMIC_ACQUIRE);
		__atomic_store_n(&cmdTail, head, __ATOMIC_RELEASE);
		sid.set_chip_model(__atomic_load_n(&chip8580, __ATOMIC_RELAXED) ? MOS8580 : MOS6581);
		sid.reset();
		for (int r = 0; r <= 24; ++r) {
			sid.write(r, __atomic_load_n(&regs[r], __ATOMIC_RELAXED));
		}
		return;
	}
	uint32_t tail = __atomic_load_n(&cmdTail, __ATOMIC_RELAXED);
	const uint32_t head = __atomic_load_n(&cmdHead, __ATOMIC_ACQUIRE);
	while (tail != head) {
		const SidCmd cmd = cmdRing[tail & kCmdRingMask];
		++tail;
		if (cmd.op < 32u) {
			sid.write(cmd.op, cmd.val);
		} else if (cmd.op == kCmdReset) {
			sid.reset();
		} else if (cmd.op == kCmdChipModel) {
			sid.set_chip_model(cmd.val ? MOS8580 : MOS6581);
		}
	}
	__atomic_store_n(&cmdTail, tail, __ATOMIC_RELEASE);
}

void AudioPlaySID::stop(void)
{
	playing = false;	
}

void AudioPlaySID::update(void * stream, int len) {
	// only update if we're playing
	if (!playing) return;

	flushCmdRing();
	cycle_count delta_t = csdelta;
	
	sidptr->clock(delta_t, (short int*)stream, len);
	__atomic_store_n(&cachedOsc3, (uint8_t)sid.read(0x1b), __ATOMIC_RELAXED);
	__atomic_store_n(&cachedEnv3, (uint8_t)sid.read(0x1c), __ATOMIC_RELAXED);
}

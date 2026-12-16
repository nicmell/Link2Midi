// sync.scd: sclang as a second peer in link2midi's Link session.
(
s.waitForBoot {
	SynthDef(\tick, { |freq = 1000, amp = 0.2|
		var env = Env.perc(0.001, 0.05).ar(Done.freeSelf);
		OffsetOut.ar(0, (SinOsc.ar(freq) * env * amp) ! 2);
	}).add;
	s.sync;

	~link = LinkClock(1).latency_(s.latency); // 60 BPM is discarded when a session exists
	~link.quantum = 4;                          // the same value as link2midi --quantum
	~startLead = 0.3;                           // link2midi's kStartLead, in seconds

	// ~metro: always on, its bar lines on the session's bar lines.
	~metro = Pbind(\instrument, \tick, \dur, 1, \freq, Pseq([1600, 1000, 1000, 1000], inf))
		.play(~link, quant: 4);

	// ~part: plays while link2midi's transport plays.
	~part = Pbind(\instrument, \tick, \dur, 0.25, \amp, 0.1, \freq, Pseq([400, 500, 600, 800], inf));
	~watcher = SimpleController(~link)
	.put(\numPeers, { "Link peers: %".format(~link.numPeers).postln })
	.put(\tempo, { "tempo: % BPM".format(~link.tempo * 60).postln })
	.put(\linkStart, {
		// ~link.beats leads Link time by ~link.latency seconds.
		var bar = (~link.beats + ((~startLead - ~link.latency) * ~link.tempo)).roundUp(~link.beatsPerBar);
		~link.schedAbs(bar, { ~player = ~part.play(~link); nil });
	})
	.put(\linkStop, { ~player.stop; ~player = nil });
};
)

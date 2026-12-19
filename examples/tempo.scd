// tempo.scd: sclang sets the tempo of link2midi's Link session, with a click on each beat.
(
if(~end.notNil) { ~end.value }; // a second evaluation replaces the first
s.waitForBoot {
	SynthDef(\tick, { |freq = 1000, amp = 0.2|
		var env = Env.perc(0.001, 0.05).ar(Done.freeSelf);
		OffsetOut.ar(0, (SinOsc.ar(freq) * env * amp) ! 2);
	}).add;
	s.sync;

	~link = LinkClock(2).latency_(s.latency); // 120 BPM only if no session exists
	~link.quantum = 4;                         // the same value as --quantum

	~metro = Pbind(\instrument, \tick, \dur, 1, \freq, Pseq([1600, 1000, 1000, 1000], inf))
		.play(~link, quant: 4);

	~watcher = SimpleController(~link)
	.put(\numPeers, { "Link peers: %".format(~link.numPeers).postln })
	.put(\tempo, { "tempo: % BPM".format((~link.tempo * 60).round(0.01)).postln })
	.put(\linkStart, { "transport: start".postln })
	.put(\linkStop, { "transport: stop".postln });

	~bpm = { |bpm| ~link.tempo = bpm / 60 };
	~nudge = { |delta| ~link.tempo = ~link.tempo + (delta / 60) };
	~end = {
		~metro.stop;
		~watcher.remove;
		if(~link.isRunning) { ~link.stop };
	};
};
)

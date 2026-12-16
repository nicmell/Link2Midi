// Test script: sclang as a Link peer that reports to clockprobe over OSC/UDP.
// Run: sclang tools/linkclock-test.scd
(
var probePort = 57999; // clockprobe's kOscPort
var probe = NetAddr("127.0.0.1", probePort);
var t0 = Main.elapsedTime;
var log = { |msg| "[sclang %] %".format((Main.elapsedTime - t0).round(0.01), msg).postln };
var startLead = 0.3; // link2midi's kStartLead, in seconds

l = LinkClock(1).latency_(0); // 60 BPM on purpose; no server here, so no latency
log.("created: tempo % BPM, peers %".format(l.tempo * 60, l.numPeers));

SimpleController(l)
.put(\numPeers, { log.("peers: %".format(l.numPeers)) })
.put(\tempo, { log.("tempo: % BPM".format((l.tempo * 60).round(0.01))) })
.put(\linkStart, {
	// l.beats leads Link time by l.latency seconds.
	var bar = (l.beats + ((startLead - l.latency) * l.tempo)).roundUp(l.beatsPerBar);
	log.("linkStart: part starts at beat %".format(bar));
	l.schedAbs(bar, { probe.sendMsg("/start", l.beats); nil });
})
.put(\linkStop, { log.("linkStop") });

SystemClock.sched(3, {
	log.("pinging every beat: tempo % BPM, peers %, beats %, quantum %"
		.format(l.tempo * 60, l.numPeers, l.beats.round(0.001), l.quantum));
	Routine { loop { probe.sendMsg("/beat", l.beats); 1.wait } }.play(l, quant: 1);
	nil
});
SystemClock.sched(26, { log.("done"); 0.exit; nil });
)

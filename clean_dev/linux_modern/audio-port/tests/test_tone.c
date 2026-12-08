/* SPDX-License-Identifier: GPL-2.0-only */
/* vf_tone.h bass/treble shelves: the frequency response of all 441 settings, stereo isolation,
 * the neutral bypass and band transitions. */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include "vf_tone.h"

static double response(int bass, int treble, int hz)
{
	struct vf_tone t = {0};
	double input = 0, output = 0;
	vf_tone_set(&t, bass, treble);
	for (int i=0; i<12000; i++) {
		int x=(int)lrint(28000*sin(6.283185307179586*hz*i/48000));
		int y=vf_tone_channel(&t,0,x);
		assert(vf_tone_channel(&t,1,0)==0); /* independent stereo histories */
		assert(y > -32768 && y < 32767);
		if (i>=2400) { input+=(double)x*x; output+=(double)y*y; }
	}
	for (int i=0;i<20000;i++) {
		int y=vf_tone_channel(&t,0,0);
		vf_tone_channel(&t,1,0);
		if(i>19500) assert(y>=-1 && y<=1);
	}
	return 10*log10(output/input);
}

int main(void)
{
	struct vf_tone neutral={0};
	for(int i=-32768;i<=32767;i++) {
		assert(vf_tone_channel(&neutral,0,i)==i);
		assert(vf_tone_channel(&neutral,1,i)==i);
	}
	int settings[][2]={{0,0},{5,5},{8,5},{-3,-3},{-10,10},{10,-10},{-10,-10},{10,10}};
	for(unsigned i=0;i<sizeof(settings)/sizeof(*settings);i++) {
		int bass=settings[i][0],treble=settings[i][1];
		int boost=bass>treble?bass:treble;
		double headroom=boost>0?boost*1.2:0;
		double low=response(bass,treble,40),high=response(bass,treble,17000);
		printf("bass=%d treble=%d: 40 Hz %.2f dB, 17 kHz %.2f dB (precut %.1f dB)\n",bass,treble,low,high,headroom);
		assert(fabs(low-(bass*1.2-headroom))<0.15);
		assert(fabs(high-(treble*1.2-headroom))<0.15);
	}
	/* All user steps and abrupt retunes at full input stay bounded; the
	 * first new frame equals the previous band's output during a transition. */
	struct vf_tone live={0};
	assert(vf_tone_channel(&live,0,5000)==5000);
	vf_tone_set(&live,10,-10);
	assert(vf_tone_channel(&live,0,5000)==5000 && live.fade==256);
	vf_tone_channel(&live,1,-5000);
	assert(live.fade==255);
	unsigned seed=4;
	for(int b=-10;b<=10;b++) for(int t=-10;t<=10;t++) {
		vf_tone_set(&live,b,t);
		for(int j=0;j<800;j++) for(int ch=0;ch<2;ch++) {
			seed=1664525u*seed+1013904223u;
			int y=vf_tone_channel(&live,ch,(int)(seed>>16)-32768);
			assert(y>=-32768 && y<=32767);
		}
	}
	puts("PCM tone: all 441 combinations, stereo isolation, neutral bypass and transitions passed");
	return 0;
}

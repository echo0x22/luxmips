// SPDX-License-Identifier: GPL-2.0-only
package org.luxmips.cast;

import java.io.IOException;
import java.net.InetAddress;
import java.nio.file.Files;
import java.nio.file.Path;
import java.security.SecureRandom;
import java.util.Collections;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.concurrent.atomic.AtomicInteger;

/** Desktop test of Lxc2Client against the real luxcastd-sim, run by wire.sh in a loopback-only
 * namespace: discovery, pairing with the simulator's PIN, encrypted media, receiver feedback
 * and reconnect. */
public class WireTest {
    private static void check(boolean condition, String text) {
        if(!condition) throw new AssertionError(text);
    }
    private static String localPin(Path state) throws IOException {
        // Only the isolated simulator fixture uses its local state file as a substitute for a user.
        for(int i=0;i<100;i++) {
            for(String line: Files.readAllLines(state)) if(line.matches("pin=[0-9]{6}")) return line.substring(4);
            try { Thread.sleep(30); } catch(InterruptedException e) { throw new IOException(e); }
        }
        throw new IOException("No PIN on simulator");
    }
    private static void waiting(Path state) throws Exception {
        for(int i=0;i<80;i++) {
            if(Files.readAllLines(state).contains("state=waiting")) return;
            Thread.sleep(50);
        }
        throw new AssertionError("Receiver failed to return to waiting");
    }
    public static void main(String[] args) throws Exception {
        Path state=Path.of(args[0]);
        byte[] au=Files.readAllBytes(Path.of(args[1]));
        List<Lxc2Client.Receiver> receivers=Lxc2Client.discover(
            Collections.singleton(InetAddress.getByName("127.0.0.1")),250);
        check(receivers.size()==1 && receivers.get(0).name.equals("Phone sender test"),"discovery");
        Lxc2Client.Receiver receiver=receivers.get(0);
        byte[] cid=new byte[16];
        new SecureRandom().nextBytes(cid);
        Map<String,byte[]> known=new HashMap<>();
        Lxc2Client.PairStore store=new Lxc2Client.PairStore() {
            public byte[] load(String id) { return known.get(id); }
            public void save(String id,byte[] key) { known.put(id,key); }
        };
        try(Lxc2Client client=new Lxc2Client(cid,"Android wire test",store,null)) {
            Lxc2Client.Receiver changed=new Lxc2Client.Receiver(receiver.host,receiver.port,
                    "00000000000000000000000000000000",receiver.name);
            try { client.connect(changed,n -> { throw new AssertionError("unexpected prompt"); }); throw new AssertionError("changed receiver accepted"); }
            catch(IOException expected) { check(expected.getMessage().contains("identity changed"),expected.toString()); }
        }
        try(Lxc2Client client=new Lxc2Client(cid,"Android wire test",store,null)) {
            try {
                client.connect(receiver.host,receiver.port,n -> localPin(state).equals("000000")?"111111":"000000");
                throw new AssertionError("Wrong PIN accepted");
            } catch(IOException expected) { check(expected.getMessage().contains("PIN"),expected.toString()); }
            check(known.isEmpty(),"a rejected pairing wrote a secret");
        }
        Thread.sleep(180);
        AtomicInteger shown=new AtomicInteger(), prompts=new AtomicInteger(), closed=new AtomicInteger(), audioSeen=new AtomicInteger();
        Lxc2Client.Events feedback=new Lxc2Client.Events() {
            public void onShown(long pts) { shown.incrementAndGet(); }
            public void onClosed(String why) { closed.incrementAndGet(); }
            public void onStats(String stats) {
                if(stats.matches(".*audio_ms=[1-9][0-9]*.*")) audioSeen.incrementAndGet();
            }
        };
        for(int round=0;round<2;round++) {
            int begin=shown.get();
            try(Lxc2Client client=new Lxc2Client(cid,"Android wire test",store,feedback)) {
                Lxc2Client.PinPrompt prompt=n -> {
                    check(prompts.incrementAndGet()==1,"repeat PIN prompt");
                    return localPin(state);
                };
                if(round==0) client.connect(receiver,prompt);
                else client.connect("localhost",receiver.port,prompt);
                client.configureVideo(1280,720,30);
                client.configurePcm(48000,2);
                byte[] pcm=new byte[1920];  // ten milliseconds of deterministic stereo tone
                long start=System.nanoTime();
                for(int i=0;i<220;i++) {
                    long pts=start/1000+i*10000L;
                    if (i%3==0) client.sendVideo(au,true,pts);
                    for(int j=0;j<480;j++) {
                        int v=(int)(Math.sin((i*480+j)*2*Math.PI*330/48000)*768);
                        pcm[4*j]=pcm[4*j+2]=(byte)v; pcm[4*j+1]=pcm[4*j+3]=(byte)(v>>8);
                    }
                    client.sendPcm(pcm,pcm.length,pts);
                    long until=start+(i+1)*10000000L-System.nanoTime();
                    if(until>0) Thread.sleep(until/1000000L,(int)(until%1000000L));
                }
                check(Files.readAllLines(state).contains("kind=phone"),"peer kind");
                check(shown.get()-begin>45,"fewer than 45 shown frames, got "+(shown.get()-begin));
                System.out.println("session "+(round+1)+": 1280x720 shown="+(shown.get()-begin)+", PCM samples sent="+(220*480));
            }
            waiting(state);
        }
        check(known.size()==1 && known.containsKey(receiver.id),"unexpected receiver identity");
        check(prompts.get()==1 && closed.get()==2 && audioSeen.get()>0,"pairing/closure/audio queue");
        System.out.println("PASS discovery, wrong PIN, authenticated encrypted media feedback, PCM at receiver, same identity through alias, cleanup");
    }
}

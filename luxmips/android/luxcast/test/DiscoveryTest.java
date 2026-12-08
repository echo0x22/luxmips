// SPDX-License-Identifier: GPL-2.0-only
package org.luxmips.cast;

import java.io.*;
import java.net.*;
import java.nio.charset.StandardCharsets;
import java.util.*;

/** Shared-prefix projectors behind a hotspot that forwards discovery from its own IP. */
public class DiscoveryTest {
    static final String SID="abcd1234abcd1234abcd1234abcd1234";
    static final String B="11111111222222223333333344444444";
    static final String GW="127.0.0.2", BOARD="127.0.0.53";
    static void check(boolean ok,String what) { if(!ok) throw new AssertionError(what); }
    static byte[] reply(byte[] q,int n,String ip) throws IOException {
        ByteArrayOutputStream out=new ByteArrayOutputStream();
        DataOutputStream d=new DataOutputStream(out);
        d.write(q,0,2); d.writeShort(0x8400);d.writeShort(1);d.writeShort(1);d.writeInt(0);
        d.write(q,12,n-12);
        d.writeShort(0xc00c);d.writeShort(1);d.writeShort(1);d.writeInt(10);d.writeShort(4);
        d.write(InetAddress.getByName(ip).getAddress());
        return out.toByteArray();
    }
    static class Fixture implements AutoCloseable {
        final DatagramSocket gateway,board,dns;
        volatile Throwable error;
        volatile boolean stop,asked,confirmed;
        final List<Thread> threads=new ArrayList<>();
        Fixture(String announcement,String directedSid,boolean mdns) throws Exception {
            gateway=new DatagramSocket(new InetSocketAddress(GW,7330));
            board=new DatagramSocket(new InetSocketAddress(BOARD,7330));
            dns=new DatagramSocket(new InetSocketAddress(GW,5353));
            listen(gateway,(p,b)->{
                check(new String(b,0,p.getLength(),StandardCharsets.US_ASCII).equals("LXC2? addr"),"extended request");
                if(announcement!=null) send(gateway,announcement.getBytes(StandardCharsets.UTF_8),p);
            });
            listen(board,(p,b)->{
                confirmed=true;
                // The real address received the directed request. Its reply is SNATed again.
                send(gateway,("LXC2 1 7330 7380 "+directedSid+" The projector").getBytes(StandardCharsets.UTF_8),p);
            });
            listen(dns,(p,b)->{
                asked=true;
                check(p.getPort()!=5353 && p.getLength()==31 && b[29]==(byte)128 && b[30]==1,"legacy QU query");
                byte[] answer=reply(b,p.getLength(),BOARD);
                int id=((b[0]&255)<<8)|(b[1]&255);
                check(Lxc2Discovery.parseA(answer,answer.length,id).get(0).getHostAddress().equals(BOARD),"compressed address");
                check(Lxc2Discovery.parseA(answer,answer.length,id^1).isEmpty(),"wrong transaction");
                check(Lxc2Discovery.parseA(answer,answer.length-1,id).isEmpty(),"truncated record");
                byte[] other=answer.clone(); other[13]='n';
                check(Lxc2Discovery.parseA(other,other.length,id).isEmpty(),"other owner");
                byte[] ttl=answer.clone();ttl[40]=0;
                check(Lxc2Discovery.parseA(ttl,ttl.length,id).isEmpty(),"goodbye record");
                byte[] loop=answer.clone();loop[32]=31;
                check(Lxc2Discovery.parseA(loop,loop.length,id).isEmpty(),"invalid compressed name");
                if(mdns) send(dns,answer,p);
            });
        }
        interface Handler { void handle(DatagramPacket p,byte[] b) throws Exception; }
        void listen(DatagramSocket s,Handler f) {
            Thread thread=new Thread(()->{
                try {
                    byte[] b=new byte[512];
                    while(!stop) {
                        DatagramPacket p=new DatagramPacket(b,b.length);s.receive(p);f.handle(p,b);
                    }
                } catch(Throwable e) { if(!stop)error=e; }
            });
            thread.start();threads.add(thread);
        }
        void send(DatagramSocket s,byte[] data,DatagramPacket to) throws IOException {
            s.send(new DatagramPacket(data,data.length,to.getSocketAddress()));
        }
        public void close() {
            stop=true;gateway.close();board.close();dns.close();
            for(Thread t:threads)try {t.join(1000);} catch(InterruptedException e){throw new AssertionError(e);}
            if(error!=null)throw new AssertionError(error);
        }
    }
    static void verify(String advertisement,String directedSid,boolean mdns,String expect) throws Exception {
        try(Fixture f=new Fixture(advertisement,directedSid,mdns)) {
            InetAddress gw=InetAddress.getByName(GW);
            List<Lxc2Discovery.Subnet> networks=List.of(new Lxc2Discovery.Subnet(InetAddress.getByName("127.0.0.1"),24));
            long start=System.nanoTime();
            List<Lxc2Client.Receiver> peers=Lxc2Discovery.find(Set.of(gw),networks,List.of(),gw,500);
            check(peers.size()==1 && peers.get(0).host.equals(expect) && peers.get(0).id.equals(SID),
                    "expected "+expect+", received "+(peers.isEmpty()?"none":peers.get(0).host));
            check(f.asked && (f.confirmed || !mdns),"missing service discovery query");
            check(System.nanoTime()-start<1000000000L,"deadline");
        }
    }
    public static void main(String[] args) throws Exception {
        Lxc2Discovery.Subnet actual=new Lxc2Discovery.Subnet(InetAddress.getByName("10.20.89.82"),22);
        check(actual.contains(InetAddress.getByName("10.20.91.53")),"/22 valid");
        check(!actual.contains(InetAddress.getByName("10.20.92.53")),"/22 off-link");
        check(!actual.contains(InetAddress.getByName("10.20.91.255")),"/22 broadcast");
        String v1="LXC2 1 7330 7380 "+SID+" The projector";
        verify(v1,SID,true,BOARD);
        verify(null,SID,true,BOARD);
        verify(v1,B,true,GW);
        verify("LXC2 2 7330 7380 "+SID+" "+BOARD+" The projector",SID,false,BOARD);
        verify("LXC2 2 7330 7380 "+SID+" 127.1.0.53 The projector",SID,false,GW);
        System.out.println("PASS rewritten source: correct legacy mDNS A plus matching directed SID, reject mismatch, prefer v2 advertised on-link address, reject off-link v2, compressed DNS records checked");
    }
}

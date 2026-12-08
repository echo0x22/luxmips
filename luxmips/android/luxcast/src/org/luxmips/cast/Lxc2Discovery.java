// SPDX-License-Identifier: GPL-2.0-only
package org.luxmips.cast;

import java.io.IOException;
import java.net.*;
import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.security.SecureRandom;
import java.util.*;

/** IPv4/LAN discovery. Wi-Fi gateways may rewrite the source of a broadcast reply.
 * The receiver ID is authenticated by Lxc2Client.connect(Receiver,...). */
final class Lxc2Discovery {
    private static final byte[] QUERY = "LXC2? addr".getBytes(StandardCharsets.US_ASCII);
    private static final byte[] MDNS_NAME = {7,'l','u','x','m','i','p','s',5,'l','o','c','a','l',0};
    private static final String NAME = "luxmips.local";
    private static final SecureRandom RANDOM = new SecureRandom();

    static final class Subnet {
        final InetAddress local;
        final int prefix;
        Subnet(InetAddress local,int prefix) { this.local=local; this.prefix=prefix; }
        boolean contains(InetAddress address) {
            byte[] a=address.getAddress(), b=local.getAddress();
            if(a.length!=4 || b.length!=4 || prefix<=0 || prefix>32 ||
                    address.isAnyLocalAddress() || address.isMulticastAddress() ||
                    address.isLoopbackAddress()!=local.isLoopbackAddress()) return false;
            int value=ByteBuffer.wrap(a).getInt(), localValue=ByteBuffer.wrap(b).getInt();
            int mask=-1 << (32-prefix);
            if (((value^localValue)&mask)!=0) return false;
            int host=value&~mask;
            return prefix>=31 || (host!=0 && host!=~mask);
        }
    }
    static List<Lxc2Client.Receiver> find(Set<InetAddress> explicit,int timeoutMs) throws IOException {
        if(timeoutMs<1 || timeoutMs>10000) throw new IllegalArgumentException("Discovery requires 1–10000 ms");
        Set<InetAddress> targets = new LinkedHashSet<>();
        List<Subnet> networks = new ArrayList<>();
        List<NetworkInterface> ifaces = new ArrayList<>();
        if(explicit!=null) targets.addAll(explicit);
        else targets.add(InetAddress.getByName("255.255.255.255"));
        boolean loop = explicit!=null && explicit.stream().anyMatch(InetAddress::isLoopbackAddress);
        for(NetworkInterface nic:Collections.list(NetworkInterface.getNetworkInterfaces())) {
            if(!nic.isUp() || (nic.isLoopback() && !loop)) continue;
            for(InterfaceAddress a:nic.getInterfaceAddresses()) {
                if(!(a.getAddress() instanceof Inet4Address)) continue;
                networks.add(new Subnet(a.getAddress(),a.getNetworkPrefixLength()));
                if(!ifaces.contains(nic)) ifaces.add(nic);
                if(explicit==null && a.getBroadcast()!=null) targets.add(a.getBroadcast());
            }
        }
        return find(targets,networks,ifaces,InetAddress.getByName("224.0.0.251"),timeoutMs);
    }
    private static boolean onLink(InetAddress a,List<Subnet> networks) {
        for(Subnet n:networks) if(n.contains(a)) return true;
        return false;
    }
    static List<Lxc2Client.Receiver> find(Set<InetAddress> targets,List<Subnet> networks,
            List<NetworkInterface> ifaces,InetAddress mdnsGroup,int timeoutMs) throws IOException {
        long start=System.nanoTime(), end=start+timeoutMs*1000000L;
        long firstEnd=start+timeoutMs*640000L;
        int id=1+RANDOM.nextInt(65535);
        byte[] question=ByteBuffer.allocate(12+MDNS_NAME.length+4).putShort((short)id).putShort((short)0)
                .putShort((short)1).putShort((short)0).putShort((short)0).putShort((short)0)
                .put(MDNS_NAME).putShort((short)1).putShort((short)0x8001).array();
        Map<String,Lxc2Client.Receiver> found=new LinkedHashMap<>();
        Set<String> preferred=new HashSet<>();
        Set<InetAddress> resolved=new LinkedHashSet<>();
        try(MulticastSocket udp=new MulticastSocket(0)) {
            udp.setBroadcast(true);
            udp.setTimeToLive(255);
            for(InetAddress t:targets) send(udp,t,Lxc2Client.PORT,QUERY);
            if(ifaces.isEmpty()) send(udp,mdnsGroup,5353,question);
            for(NetworkInterface nic:ifaces) {
                try { udp.setNetworkInterface(nic); send(udp,mdnsGroup,5353,question); }
                catch(SocketException ignored) { /* interface changed during discovery */ }
            }
            byte[] buffer=new byte[1500];
            DatagramPacket p;
            // Both queries leave immediately. Reserve the tail for directed confirmation.
            while((p=receive(udp,buffer,firstEnd))!=null) {
                if(p.getPort()==5353) {
                    for(InetAddress a:parseA(p.getData(),p.getLength(),id))
                        if(onLink(a,networks) && resolved.size()<4) resolved.add(a);
                } else if(p.getPort()==Lxc2Client.PORT) {
                    Advert a=advert(p);
                    if(a==null) continue;
                    boolean verified=a.ip!=null && onLink(a.ip,networks);
                    InetAddress host=verified ? a.ip : p.getAddress();
                    if(!onLink(host,networks)) continue;
                    if(verified || !preferred.contains(a.id)) found.put(a.id,a.at(host));
                    if(verified) preferred.add(a.id);
                }
            }
        }
        // Query each explicit A address from its own ephemeral port. The AP might NAT
        // even this reply. Associate it with the queried A RDATA and the echoed SID.
        Set<String> seenOnBroadcast=new HashSet<>(found.keySet());
        int remaining=resolved.size();
        for(InetAddress ip:resolved) {
            long now=System.nanoTime(), until=now+Math.max(0,end-now)/remaining--;
            try(DatagramSocket direct=new DatagramSocket()) {
                send(direct,ip,Lxc2Client.PORT,QUERY);
                byte[] buffer=new byte[300]; DatagramPacket p;
                while((p=receive(direct,buffer,until))!=null) {
                    Advert a=p.getPort()==Lxc2Client.PORT ? advert(p) : null;
                    if(a==null || (!seenOnBroadcast.isEmpty() && !seenOnBroadcast.contains(a.id))) continue;
                    if(!preferred.contains(a.id)) found.put(a.id,a.at(ip));
                    break;
                }
            }
        }
        return new ArrayList<>(found.values());
    }

    private static void send(DatagramSocket s,InetAddress ip,int port,byte[] bytes) {
        try { s.send(new DatagramPacket(bytes,bytes.length,ip,port)); }
        catch(IOException ignored) { /* An active route on another interface can still answer. */ }
    }
    private static DatagramPacket receive(DatagramSocket s,byte[] buf,long deadline) throws IOException {
        long left=deadline-System.nanoTime();
        if(left<=0) return null;
        s.setSoTimeout((int)((left+999999)/1000000));
        DatagramPacket p=new DatagramPacket(buf,buf.length);
        try { s.receive(p); return p; } catch(SocketTimeoutException done) { return null; }
    }
    private static final class Advert {
        final String id,name; final int port; final InetAddress ip;
        Advert(String id,String name,int port,InetAddress ip) {this.id=id;this.name=name;this.port=port;this.ip=ip;}
        Lxc2Client.Receiver at(InetAddress host) {return new Lxc2Client.Receiver(host.getHostAddress(),port,id,name);}
    }
    private static Advert advert(DatagramPacket p) throws IOException {
        String s=new String(p.getData(),0,p.getLength(),StandardCharsets.UTF_8);
        boolean v2=s.startsWith("LXC2 2 ");
        if(!v2 && !s.startsWith("LXC2 1 ")) return null;
        String[] f=s.split(" ",v2 ? 7 : 6);
        if(f.length!=(v2 ? 7 : 6) || !f[2].matches("[0-9]{1,5}") || !f[4].matches("[0-9a-f]{32}")) return null;
        int port=Integer.parseInt(f[2]);
        String name=f[f.length-1];
        if(port<1 || port>65535 || name.isEmpty() || name.length()>64 || name.matches("(?s).*\\p{Cntrl}.*")) return null;
        InetAddress ip=null;
        if(v2) {
            String[] quad=f[5].split("\\.",-1);
            if(quad.length!=4) return null;
            byte[] bytes=new byte[4];
            for(int i=0;i<4;i++) {
                if(!quad[i].matches("[0-9]{1,3}")) return null;
                int part=Integer.parseInt(quad[i]); if(part>255) return null;
                bytes[i]=(byte)part;
            }
            ip=InetAddress.getByAddress(bytes);
        }
        return new Advert(f[4],name,port,ip);
    }
    private static int u16(byte[] b,int p) { return (b[p]&255)<<8 | b[p+1]&255; }
    // Advance a wire-name cursor, expanding backward compression pointers within this packet.
    private static String name(byte[] b,int size,int[] cursor) throws IOException {
        StringBuilder s=new StringBuilder(); int p=cursor[0],next=-1;
        for(int hops=0;hops<100 && p<size;hops++) {
            int label=b[p++]&255;
            if(label==0) { cursor[0]=next<0 ? p : next; return s.toString(); }
            if((label&0xc0)==0xc0) {
                if(p>=size) break;
                int to=((label&63)<<8)|(b[p]&255);
                if(to>=p-1) break;
                if(next<0) next=p+1;
                p=to;
            } else {
                if(label>63 || p+label>size || s.length()+label+1>255) break;
                if(s.length()>0) s.append('.');
                for(int j=0;j<label;j++) {
                    int ch=b[p++]&255;
                    // A DNS label may contain a literal dot; never confuse it with a label separator.
                    s.append(ch=='.' || ch>127 ? '\ufffd' : (char)ch);
                }
            }
        }
        throw new IOException("Invalid DNS name");
    }
    static List<InetAddress> parseA(byte[] data,int size,int id) {
        List<InetAddress> out=new ArrayList<>();
        if(size<12 || size>data.length || u16(data,0)!=id || (u16(data,2)&0xfa0f)!=0x8000 ||
                u16(data,4)!=1) return out;
        int[] cur={12};
        try {
            if(!NAME.equalsIgnoreCase(name(data,size,cur)) || cur[0]+4>size ||
                    u16(data,cur[0])!=1 || (u16(data,cur[0]+2)&0x7fff)!=1) return out;
            cur[0]+=4;
            for(int i=0;i<u16(data,6);i++) {
                String owner=name(data,size,cur);
                int p=cur[0];
                if(p+10>size) throw new IOException("Short DNS resource record");
                int len=u16(data,p+8);
                if(p+10+len>size) throw new IOException("Short DNS RDATA");
                if(NAME.equalsIgnoreCase(owner) && u16(data,p)==1 && (u16(data,p+2)&0x7fff)==1 &&
                        (u16(data,p+4)!=0 || u16(data,p+6)!=0) && len==4)
                    out.add(InetAddress.getByAddress(Arrays.copyOfRange(data,p+10,p+14)));
                cur[0]=p+10+len;
            }
        } catch(IOException invalid) { out.clear(); }
        return out;
    }
}

package org.tunki.platform;

import android.media.midi.*;
import android.os.Handler;
import org.json.JSONArray;
import org.json.JSONObject;
import org.json.JSONException;
import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.util.*;
import java.util.concurrent.ConcurrentHashMap;

final class AndroidMIDI {
    private static MidiManager manager;
    private static final Map<String,Integer> identifiers = new HashMap<>();
    private static final Map<Integer,Endpoint> endpoints = new ConcurrentHashMap<>();
    private static final Map<Integer,Connection> open = new ConcurrentHashMap<>();
    private static int next = 1;
    private static final class Endpoint { final MidiDeviceInfo info; final MidiDeviceInfo.PortInfo port; Endpoint(MidiDeviceInfo info,MidiDeviceInfo.PortInfo port){this.info=info;this.port=port;} }
    private static final class Connection { volatile MidiDevice device; volatile MidiInputPort input; volatile MidiOutputPort output; void close(){try{if(input!=null)input.close();if(output!=null)output.close();if(device!=null)device.close();}catch(IOException ignored){}} }
    private static final MidiManager.DeviceCallback callback = new MidiManager.DeviceCallback() {
        @Override public void onDeviceAdded(MidiDeviceInfo info){ PALHost.emit("midi.changed"); }
        @Override public void onDeviceRemoved(MidiDeviceInfo info){ for(Map.Entry<Integer,Endpoint> entry:endpoints.entrySet()) if(entry.getValue().info.getId()==info.getId()) disconnect(entry.getKey()); PALHost.emit("midi.changed"); }
        @Override public void onDeviceStatusChanged(MidiDeviceStatus status){ PALHost.emit("midi.changed"); }
    };
    private static MidiManager manager(){if(manager==null){manager=PALHost.context.getSystemService(MidiManager.class);if(manager!=null)manager.registerDeviceCallback(callback,PALHost.main);}return manager;}
    private static synchronized JSONArray enumerate(){
        JSONArray values=new JSONArray(); MidiManager midi=manager(); if(midi==null)return values;
        Set<Integer> current=new HashSet<>();
        for(MidiDeviceInfo device:midi.getDevices()) for(MidiDeviceInfo.PortInfo port:device.getPorts()){
            String key=device.getId()+":"+port.getType()+":"+port.getPortNumber(); int id=identifiers.computeIfAbsent(key,k->next++); current.add(id); endpoints.put(id,new Endpoint(device,port));
            android.os.Bundle properties=device.getProperties(); values.put(PALHost.object("id",id,"direction",port.getType()==MidiDeviceInfo.PortInfo.TYPE_OUTPUT?0:1,"name",port.getName(),"device",properties.getString(MidiDeviceInfo.PROPERTY_NAME,""),"manufacturer",properties.getString(MidiDeviceInfo.PROPERTY_MANUFACTURER,""),"model",properties.getString(MidiDeviceInfo.PROPERTY_PRODUCT,""),"virtual",device.getType()==MidiDeviceInfo.TYPE_VIRTUAL));
        }
        for(int id:new ArrayList<>(endpoints.keySet()))if(!current.contains(id)){disconnect(id);endpoints.remove(id);} return values;
    }
    private static void disconnect(int id){Connection c=open.remove(id);if(c!=null)c.close();}
    private static final class Receiver extends MidiReceiver {
        final int id; int running,status,needed; ByteArrayOutputStream message=new ByteArrayOutputStream(); boolean sysex;
        Receiver(int id){this.id=id;}
        void emit(byte[] data,long timestamp){PALHost.emit("midi.data","id",id,"timestamp",timestamp/1e9,"data",PALHost.base64(data));}
        int length(int value){if(value<0xf0)return ((value&0xf0)==0xc0||(value&0xf0)==0xd0)?1:2;return value==0xf2?2:value==0xf1||value==0xf3?1:0;}
        @Override public synchronized void onSend(byte[] data,int offset,int count,long timestamp){
            for(int i=offset;i<offset+count;i++){int value=data[i]&255;
                if(value>=0xf8){emit(new byte[]{(byte)value},timestamp);continue;}
                if(sysex){if(value==0xf7){message.write(value);emit(message.toByteArray(),timestamp);message.reset();sysex=false;}else if(value<0x80){if(message.size()<65536)message.write(value);else{message.reset();sysex=false;}}else{sysex=false;message.reset();}if(value<0x80||value==0xf7)continue;}
                if(value>=0x80){message.reset();if(value==0xf0){sysex=true;running=0;message.write(value);continue;}status=value;running=value<0xf0?value:0;needed=length(value);message.write(value);if(needed==0){emit(message.toByteArray(),timestamp);message.reset();status=0;}continue;}
                if(status==0){if(running==0)continue;status=running;needed=length(status);message.write(status);}
                message.write(value);if(--needed==0){emit(message.toByteArray(),timestamp);message.reset();status=0;}
            }
        }
    }
    static JSONObject command(String op,JSONObject data)throws JSONException,IOException{
        MidiManager midi=manager();if(midi==null)return PALHost.result(PALHost.UNSUPPORTED);
        if(op.equals("midi.enumerate"))return PALHost.result(PALHost.SUCCESS,"endpoints",enumerate());
        int id=data.optInt("id"); Endpoint endpoint=endpoints.get(id); if(endpoint==null){enumerate();endpoint=endpoints.get(id);}
        if(op.equals("midi.disconnect")){disconnect(id);return PALHost.result(PALHost.SUCCESS);}
        if(endpoint==null)return PALHost.result(PALHost.INVALID);
        Endpoint target=endpoint;
        if(op.equals("midi.connect")){
            if(target.port.getType()!=MidiDeviceInfo.PortInfo.TYPE_OUTPUT)return PALHost.result(PALHost.INVALID);
            Connection connection=new Connection();if(open.putIfAbsent(id,connection)!=null)return PALHost.result(PALHost.SUCCESS);
            midi.openDevice(target.info,device->{if(device==null){open.remove(id,connection);PALHost.emit("midi.changed");return;}if(open.get(id)!=connection){try{device.close();}catch(IOException ignored){}return;}connection.device=device;connection.output=device.openOutputPort(target.port.getPortNumber());if(connection.output!=null)connection.output.connect(new Receiver(id));else{disconnect(id);PALHost.emit("midi.changed");}},PALHost.main);
            return PALHost.result(PALHost.SUCCESS);
        }
        if(op.equals("midi.send")){
            if(target.port.getType()!=MidiDeviceInfo.PortInfo.TYPE_INPUT)return PALHost.result(PALHost.INVALID);
            byte[] bytes=PALHost.unbase64(data);long timestamp=(long)(data.optDouble("timestamp")*1e9); Connection connection=open.get(id);
            if(connection!=null&&connection.input!=null){connection.input.send(bytes,0,bytes.length,timestamp);return PALHost.result(PALHost.SUCCESS);}
            Connection pending=new Connection();if(open.putIfAbsent(id,pending)!=null)return PALHost.result(PALHost.UNAVAILABLE);
            midi.openDevice(target.info,device->{if(device==null){open.remove(id,pending);PALHost.emit("midi.changed");return;}if(open.get(id)!=pending){try{device.close();}catch(IOException ignored){}return;}pending.device=device;pending.input=device.openInputPort(target.port.getPortNumber());try{if(pending.input!=null)pending.input.send(bytes,0,bytes.length,timestamp);else disconnect(id);}catch(IOException failure){disconnect(id);}},PALHost.main);
            return PALHost.result(PALHost.SUCCESS);
        }
        return PALHost.result(PALHost.UNSUPPORTED);
    }
    static void shutdown(){for(int id:open.keySet())disconnect(id);if(manager!=null){manager.unregisterDeviceCallback(callback);manager=null;}endpoints.clear();}
}

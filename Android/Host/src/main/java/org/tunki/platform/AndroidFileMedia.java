package org.tunki.platform;

import android.Manifest;
import android.app.Activity;
import android.app.PendingIntent;
import android.content.ContentResolver;
import android.content.ContentValues;
import android.content.Intent;
import android.content.UriPermission;
import android.database.Cursor;
import android.database.sqlite.SQLiteDatabase;
import android.graphics.Bitmap;
import android.net.Uri;
import android.os.Build;
import android.os.CancellationSignal;
import android.provider.DocumentsContract;
import android.provider.MediaStore;
import android.util.Size;

import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.util.ArrayList;
import java.util.Comparator;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Map;
import java.util.Set;
import java.util.UUID;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.atomic.AtomicInteger;

/** Native SAF and MediaStore services. The PAL thread owns C callback lifetimes. */
final class AndroidFileMedia {
    private static final int SUCCESS=0, UNSUPPORTED=1, INVALID=2, UNAVAILABLE=4, DENIED=5,
        CANCELED=6, NOT_FOUND=7, CONFLICT=8, CONSENT=9, STALE=10, IO_ERROR=11;
    private static final int READ=1, WRITE=2, PERSISTABLE=4, PERSISTENT=8, DESCENDANTS=16;
    private static final int PHOTO=1, VIDEO=2, AUDIO=4;
    private static final int FILE_OPEN=1, FILE_LIST=2, FILE_CREATE=4, FILE_RENAME=8,
        FILE_COPY=16, FILE_MOVE=32, FILE_DELETE=64, FILE_PERSIST=128, FILE_PICK=256, FILE_MATERIALIZE=512;
    private static final int MEDIA_QUERY=1, MEDIA_THUMBNAIL=4, MEDIA_IMPORT=8, MEDIA_DELETE=16,
        MEDIA_EDIT=32, MEDIA_COLLECTIONS=64, MEDIA_CHANGES=128;
    private static final String IMAGE_PERMISSION="android.permission.READ_MEDIA_IMAGES",
        VIDEO_PERMISSION="android.permission.READ_MEDIA_VIDEO", AUDIO_PERMISSION="android.permission.READ_MEDIA_AUDIO",
        SELECTED_PERMISSION="android.permission.READ_MEDIA_VISUAL_USER_SELECTED";
    private static final ExecutorService worker=Executors.newSingleThreadExecutor();
    private static final AtomicInteger nextCode=new AtomicInteger(0x7000);
    private static final Map<String,Pending> pending=new ConcurrentHashMap<>();
    private static final Map<Integer,Pending> activities=new ConcurrentHashMap<>();
    private static volatile Session session;
    private static volatile boolean filesStarted, mediaStarted;
    private static final int PERMISSION_CODE=0x6ffe;

    private static final class Failure extends Exception {
        final int outcome;
        Failure(int outcome) { this.outcome=outcome; }
    }
    private static final class Pending {
        final String channel, request, key;
        final Session session;
        final CancellationSignal cancellation=new CancellationSignal();
        volatile JSONObject operation;
        volatile Uri consentURI;
        volatile boolean awaitingInteraction;
        Pending(String channel,String request,Session session) {
            this.channel=channel; this.request=request; this.session=session; key=channel+":"+request;
        }
        void check() throws Failure { if (cancellation.isCanceled()) throw new Failure(CANCELED); }
        void finish(int result,JSONObject reply) {
            if (!pending.remove(key,this)) return;
            if (reply==null) reply=new JSONObject();
            PALHost.emit(channel+".reply", "request",request,"outcome",result,"reply",reply);
        }
    }
    private static final class Grant {
        final String id; final Uri uri, root; final int access;
        Grant(String id,Uri uri,Uri root,int access) { this.id=id; this.uri=uri; this.root=root; this.access=access; }
    }
    private static final class Session {
        final String app, path;
        final SQLiteDatabase db;
        final Map<String,Grant> temporary=new ConcurrentHashMap<>();
        Session(String app,String path) throws Exception {
            if (app.isEmpty() || app.length()>256) throw new Failure(INVALID);
            File root=new File(path).getCanonicalFile(), sandbox=new File(PALHost.context.getApplicationInfo().dataDir).getCanonicalFile();
            if (!root.getPath().startsWith(sandbox.getPath()+File.separator) && !root.equals(sandbox)) throw new Failure(DENIED);
            if (!root.isDirectory() && !root.mkdirs()) throw new Failure(UNAVAILABLE);
            this.app=app; this.path=root.getPath();
            String key=hex(MessageDigest.getInstance("SHA-256").digest(app.getBytes(StandardCharsets.UTF_8)));
            db=SQLiteDatabase.openOrCreateDatabase(new File(root,"tkp-media-"+key+".sqlite"),null);
            db.enableWriteAheadLogging(); db.setForeignKeyConstraintsEnabled(true);
            db.execSQL("CREATE TABLE IF NOT EXISTS grants(id TEXT PRIMARY KEY, uri TEXT NOT NULL, root TEXT NOT NULL, access INTEGER NOT NULL)");
            db.execSQL("CREATE TABLE IF NOT EXISTS collections(id TEXT PRIMARY KEY,name TEXT NOT NULL,kind INTEGER NOT NULL)");
            db.execSQL("CREATE TABLE IF NOT EXISTS members(collection TEXT REFERENCES collections(id) ON DELETE CASCADE, asset TEXT, position INTEGER, PRIMARY KEY(collection,asset))");
            db.execSQL("CREATE TABLE IF NOT EXISTS revisions(id INTEGER PRIMARY KEY,value INTEGER NOT NULL)");
            db.execSQL("INSERT OR IGNORE INTO revisions VALUES(1,1)");
        }
        Grant grant(String id) throws Exception {
            Grant value=temporary.get(id);
            if (value!=null) return value;
            try (Cursor cursor=db.rawQuery("SELECT uri,root,access FROM grants WHERE id=?",new String[]{id})) {
                if (!cursor.moveToFirst()) throw new Failure(DENIED);
                Grant stored=new Grant(id,Uri.parse(cursor.getString(0)),Uri.parse(cursor.getString(1)),cursor.getInt(2));
                if (!persisted(stored)) {
                    db.delete("grants","id=?",new String[]{id});
                    throw new Failure(DENIED);
                }
                return stored;
            }
        }
        List<Grant> grants() throws Exception {
            ArrayList<Grant> values=new ArrayList<>(temporary.values());
            try (Cursor cursor=db.rawQuery("SELECT id FROM grants ORDER BY id",null)) {
                while (cursor.moveToNext()) {
                    try { values.add(grant(cursor.getString(0))); } catch (Failure ignored) {}
                }
            }
            return values;
        }
        void save(Grant grant) {
            ContentValues v=new ContentValues();
            v.put("id",grant.id); v.put("uri",grant.uri.toString()); v.put("root",grant.root.toString()); v.put("access",grant.access);
            db.insertWithOnConflict("grants",null,v,SQLiteDatabase.CONFLICT_REPLACE);
            temporary.remove(grant.id);
        }
        long revision() {
            try (Cursor c=db.rawQuery("SELECT value FROM revisions WHERE id=1",null)) { return c.moveToFirst()?c.getLong(0):0; }
        }
        void change() { db.execSQL("UPDATE revisions SET value=value+1 WHERE id=1"); }
    }

    private static ContentResolver resolver() { return PALHost.context.getContentResolver(); }
    private static String hex(byte[] bytes) { StringBuilder text=new StringBuilder(); for(byte b:bytes) text.append(String.format("%02x",b&255)); return text.toString(); }
    private static JSONObject object(Object... pairs) throws JSONException {
        JSONObject v=new JSONObject(); for(int i=0;i+1<pairs.length;i+=2) v.put((String)pairs[i],pairs[i+1]); return v;
    }
    private static boolean persisted(Grant grant) {
        for(UriPermission permission:resolver().getPersistedUriPermissions()) {
            if (permission.getUri().equals(grant.uri) &&
                 ((grant.access&READ)==0 || permission.isReadPermission()) &&
                 ((grant.access&WRITE)==0 || permission.isWritePermission())) return true;
        }
        return false;
    }
    private static int intentFlags(int access) {
        return ((access&READ)!=0?Intent.FLAG_GRANT_READ_URI_PERMISSION:0)|((access&WRITE)!=0?Intent.FLAG_GRANT_WRITE_URI_PERMISSION:0);
    }
    private static Grant newGrant(Session s,Uri uri,int flags,int requested) throws Exception {
        int access=flags&(READ|WRITE);
        // Photo Picker results are read-only and do not always include grant
        // flags in the result intent. Check authority using the actual URI.
        if (access==0 && PALHost.context.checkUriPermission(uri,android.os.Process.myPid(),android.os.Process.myUid(),Intent.FLAG_GRANT_READ_URI_PERMISSION)==android.content.pm.PackageManager.PERMISSION_GRANTED)
            access=READ;
        access &= requested==0?READ|WRITE:requested&(READ|WRITE);
        if(access==0) throw new Failure(DENIED);
        if((flags&Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION)!=0) access|=PERSISTABLE;
        Uri root=uri;
        if (DocumentsContract.isTreeUri(uri)) {
            access|=DESCENDANTS;
            root=DocumentsContract.buildDocumentUriUsingTree(uri,DocumentsContract.getTreeDocumentId(uri));
        }
        Grant g=new Grant(UUID.randomUUID().toString(),uri,root,access);
        s.temporary.put(g.id,g);
        return g;
    }
    private static Grant authorized(Session s,JSONObject reference,int required) throws Exception {
        if(reference==null) throw new Failure(INVALID);
        Grant g=s.grant(reference.getString("grant"));
        Uri uri=Uri.parse(reference.getString("url"));
        if((g.access&required)!=required) throw new Failure(DENIED);
        if(!g.root.equals(uri)) {
            if((g.access&DESCENDANTS)==0 || !DocumentsContract.isDocumentUri(PALHost.context,uri) ||
                !g.root.getAuthority().equals(uri.getAuthority())) throw new Failure(DENIED);
            if(!DocumentsContract.isChildDocument(resolver(),g.root,uri)) {
                DocumentsContract.Path path=DocumentsContract.findDocumentPath(resolver(),uri);
                if(path==null||!path.getPath().contains(DocumentsContract.getDocumentId(g.root))) throw new Failure(DENIED);
            }
        }
        return g;
    }
    private static Uri url(JSONObject ref) throws Exception { if(ref==null) throw new Failure(INVALID); return Uri.parse(ref.getString("url")); }
    private static JSONObject info(Grant g,Uri uri) throws Exception {
        String[] columns={DocumentsContract.Document.COLUMN_DOCUMENT_ID,DocumentsContract.Document.COLUMN_DISPLAY_NAME,
            DocumentsContract.Document.COLUMN_MIME_TYPE,DocumentsContract.Document.COLUMN_SIZE,
            DocumentsContract.Document.COLUMN_LAST_MODIFIED,DocumentsContract.Document.COLUMN_FLAGS};
        if (DocumentsContract.isDocumentUri(PALHost.context,uri)) try(Cursor c=resolver().query(uri,columns,null,null,null)) {
            if(c!=null && c.moveToFirst()) {
                String mime=c.getString(2); boolean directory=DocumentsContract.Document.MIME_TYPE_DIR.equals(mime);
                int flags=c.getInt(5),caps=FILE_OPEN;
                if(directory) caps|=FILE_LIST;
                if((g.access&WRITE)!=0) {
                    if((flags&DocumentsContract.Document.FLAG_DIR_SUPPORTS_CREATE)!=0) caps|=FILE_CREATE;
                    if((flags&DocumentsContract.Document.FLAG_SUPPORTS_RENAME)!=0) caps|=FILE_RENAME;
                    if((flags&DocumentsContract.Document.FLAG_SUPPORTS_DELETE)!=0) caps|=FILE_DELETE;
                    if((flags&DocumentsContract.Document.FLAG_SUPPORTS_MOVE)!=0) caps|=FILE_MOVE;
                    if((flags&DocumentsContract.Document.FLAG_SUPPORTS_COPY)!=0) caps|=FILE_COPY;
                }
                if((g.access&PERSISTABLE)!=0) caps|=FILE_PERSIST;
                return object("grant",g.id,"url",uri.toString(),"identifier",uri.toString(),"name",c.getString(1),
                    "mime",mime,"kind",directory?2:1,"access",g.access,"capabilities",caps,
                    "bytes",c.isNull(3)?-1:c.getLong(3),"modified",c.isNull(4)?JSONObject.NULL:c.getLong(4)/1000.0);
            }
        } catch(IllegalArgumentException ignored) { /* Photo Picker and other non-document providers */ }
        try(Cursor c=resolver().query(uri,new String[]{"_display_name","_size"},null,null,null)) {
            if(c==null || !c.moveToFirst()) throw new Failure(NOT_FOUND);
            return object("grant",g.id,"url",uri.toString(),"identifier",uri.toString(),"name",c.getString(0),
                "mime",resolver().getType(uri),"kind",1,"access",g.access,
                "capabilities",FILE_OPEN|((g.access&PERSISTABLE)!=0?FILE_PERSIST:0),
                "bytes",c.isNull(1)?-1:c.getLong(1));
        }
    }
    private static String validName(String value) throws Failure {
        if(value==null||value.isEmpty()||value.equals(".")||value.equals("..")||value.indexOf('/')>=0||value.indexOf(0)>=0) throw new Failure(INVALID);
        return value;
    }
    private static JSONArray page(List<JSONObject> items,JSONObject input,JSONObject reply,String identity) throws Exception {
        int limit=Math.min(1024,Math.max(1,input.optInt("limit",128)==0?128:input.optInt("limit",128)));
        int offset=0; String cursor=input.optString("cursor","");
        if(!cursor.isEmpty()) {
            int last=cursor.lastIndexOf(':');
            if(last<0||!cursor.substring(0,last).equals(identity)) throw new Failure(STALE);
            offset=Integer.parseInt(cursor.substring(last+1));
            if(offset<0||offset>items.size()) throw new Failure(STALE);
        }
        JSONArray output=new JSONArray(); int end=Math.min(items.size(),offset+limit);
        for(int i=offset;i<end;i++) output.put(items.get(i));
        if(end<items.size()) reply.put("cursor",identity+":"+end);
        return output;
    }
    private static JSONObject fileOperation(Pending p,JSONObject input) throws Exception {
        int op=input.getInt("operation"); JSONObject reference=input.optJSONObject("source"), result=new JSONObject();
        if(op==11) {
            List<JSONObject> items=new ArrayList<>();
            for(Grant g:p.session.grants()) { p.check(); try { items.add(info(g,g.root)); } catch(Exception ignored) {} }
            result.put("items",page(items,input,result,Integer.toHexString(items.toString().hashCode()))); return result;
        }
        if(op==10) {
            if(reference==null)throw new Failure(INVALID);
            String id=reference.getString("grant");
            Grant grant;
            try { grant=p.session.grant(id); } catch(Failure revoked) { return result; }
            if((grant.access&PERSISTENT)!=0) {
                try { resolver().releasePersistableUriPermission(grant.uri,intentFlags(grant.access)); } catch(SecurityException ignored) {}
            }
            p.session.db.delete("grants","id=?",new String[]{id});p.session.temporary.remove(id);
            return result;
        }
        Grant g=authorized(p.session,reference,op==0||op==9?0:op==1||op==5||op==8?READ:WRITE);
        Uri uri=url(reference);
        JSONArray items=new JSONArray();
        switch(op) {
            case 0: items.put(info(g,uri)); break;
            case 1: {
                if((g.access&DESCENDANTS)==0) throw new Failure(DENIED);
                Uri children=DocumentsContract.buildChildDocumentsUriUsingTree(g.uri,DocumentsContract.getDocumentId(uri));
                List<JSONObject> list=new ArrayList<>();
                try(Cursor c=resolver().query(children,new String[]{DocumentsContract.Document.COLUMN_DOCUMENT_ID},null,null,null,p.cancellation)) {
                    if(c==null) throw new Failure(UNAVAILABLE);
                    while(c.moveToNext()) { p.check(); list.add(info(g,DocumentsContract.buildDocumentUriUsingTree(g.uri,c.getString(0)))); }
                }
                items=page(list,input,result,Integer.toHexString(list.toString().hashCode())); break;
            }
            case 2: case 3: {
                Uri created=DocumentsContract.createDocument(resolver(),uri,op==3?DocumentsContract.Document.MIME_TYPE_DIR:input.optString("mime","application/octet-stream"),validName(input.optString("name")));
                if(created==null) throw new Failure(UNAVAILABLE);
                items.put(info(g,created)); break;
            }
            case 4: {
                if((g.access&DESCENDANTS)==0) throw new Failure(UNSUPPORTED);
                Uri renamed=DocumentsContract.renameDocument(resolver(),uri,validName(input.optString("name")));
                if(renamed==null) throw new Failure(UNAVAILABLE);
                items.put(info(g,renamed)); break;
            }
            case 5: case 6: case 8: {
                JSONObject destination=input.optJSONObject("destination");
                Grant target=authorized(p.session,destination,WRITE); Uri folder=url(destination);
                String name=validName(input.optString("name",info(g,uri).optString("name")));
                Uri created=null;
                if(op==6) {
                    DocumentsContract.Path path=DocumentsContract.findDocumentPath(resolver(),uri);
                    if(path==null||path.getPath().size()<2) throw new Failure(UNSUPPORTED);
                    Uri parent=DocumentsContract.buildDocumentUriUsingTree(g.uri,path.getPath().get(path.getPath().size()-2));
                    created=DocumentsContract.moveDocument(resolver(),uri,parent,folder);
                    if(created!=null) created=DocumentsContract.buildDocumentUriUsingTree(target.uri,DocumentsContract.getDocumentId(created));
                    if(created!=null&&!name.equals(info(target,created).optString("name"))) created=DocumentsContract.renameDocument(resolver(),created,name);
                } else {
                    String mime=resolver().getType(uri);
                    if(mime==null)throw new Failure(UNSUPPORTED);
                    created=DocumentsContract.createDocument(resolver(),folder,mime,name);
                    if(created==null)throw new Failure(UNAVAILABLE);
                    try {
                        if(DocumentsContract.Document.MIME_TYPE_DIR.equals(mime))copyTree(p,g,uri,target,created,0);
                        else copy(p,uri,created);
                    } catch(Exception failure) { try { DocumentsContract.deleteDocument(resolver(),created); } catch(Exception ignored){} throw failure; }
                }
                if(created==null) throw new Failure(UNAVAILABLE);
                items.put(info(target,created)); break;
            }
            case 7: {
                if(DocumentsContract.Document.MIME_TYPE_DIR.equals(resolver().getType(uri)) && !input.optBoolean("recursive")) {
                    if((g.access&DESCENDANTS)==0) throw new Failure(UNSUPPORTED);
                    Uri children=DocumentsContract.buildChildDocumentsUriUsingTree(g.uri,DocumentsContract.getDocumentId(uri));
                    try(Cursor c=resolver().query(children,new String[]{DocumentsContract.Document.COLUMN_DOCUMENT_ID},null,null,null,p.cancellation)) {
                        if(c==null)throw new Failure(UNAVAILABLE);
                        if(c.moveToFirst())throw new Failure(CONFLICT);
                    }
                }
                if(!DocumentsContract.deleteDocument(resolver(),uri))throw new Failure(UNAVAILABLE);
                break;
            }
            case 9: {
                if((g.access&PERSISTABLE)==0) throw new Failure(UNSUPPORTED);
                resolver().takePersistableUriPermission(g.uri,intentFlags(g.access));
                Grant saved=new Grant(g.id,g.uri,g.root,g.access|PERSISTENT);
                p.session.save(saved); items.put(info(saved,uri)); break;
            }
            default: throw new Failure(UNSUPPORTED);
        }
        result.put("items",items); return result;
    }
    private static void copyTree(Pending p,Grant sourceGrant,Uri source,Grant destinationGrant,Uri destination,int depth) throws Exception {
        if(depth>=128 || (sourceGrant.access&DESCENDANTS)==0 || (destinationGrant.access&DESCENDANTS)==0)throw new Failure(UNSUPPORTED);
        if(sourceGrant.root.getAuthority().equals(destinationGrant.root.getAuthority()) &&
            (source.equals(destination) || DocumentsContract.isChildDocument(resolver(),source,destination)))throw new Failure(INVALID);
        Uri children=DocumentsContract.buildChildDocumentsUriUsingTree(sourceGrant.uri,DocumentsContract.getDocumentId(source));
        try(Cursor c=resolver().query(children,new String[]{DocumentsContract.Document.COLUMN_DOCUMENT_ID,
            DocumentsContract.Document.COLUMN_DISPLAY_NAME,DocumentsContract.Document.COLUMN_MIME_TYPE},null,null,null,p.cancellation)) {
            if(c==null)throw new Failure(UNAVAILABLE);
            while(c.moveToNext()) {
                p.check();
                Uri child=DocumentsContract.buildDocumentUriUsingTree(sourceGrant.uri,c.getString(0));
                String mime=c.getString(2); String name=validName(c.getString(1));
                Uri target=DocumentsContract.createDocument(resolver(),destination,mime,name);
                if(target==null)throw new Failure(UNAVAILABLE);
                if(DocumentsContract.Document.MIME_TYPE_DIR.equals(mime))copyTree(p,sourceGrant,child,destinationGrant,target,depth+1);
                else copy(p,child,target);
            }
        }
    }

    private static void copy(Pending p,Uri source,Uri destination) throws Exception {
        try(InputStream in=resolver().openInputStream(source); OutputStream out=resolver().openOutputStream(destination,"w")) {
            if(in==null||out==null) throw new Failure(UNAVAILABLE);
            byte[] buffer=new byte[64*1024]; int count;
            while((count=in.read(buffer))>=0) { p.check(); if(count!=0) out.write(buffer,0,count); }
            out.flush();
        }
    }
    private static int mediaAccess(int kinds) {
        if(kinds==0) kinds=PHOTO|VIDEO|AUDIO;
        if(Build.VERSION.SDK_INT<33) return PALHost.granted(Manifest.permission.READ_EXTERNAL_STORAGE)?3:
            PALHost.context.getSharedPreferences("tkp-media-permissions",0).getBoolean("asked",false)?1:0;
        int count=0,allowed=0;
        if((kinds&PHOTO)!=0) { count++; if(PALHost.granted(IMAGE_PERMISSION)) allowed++; }
        if((kinds&VIDEO)!=0) { count++; if(PALHost.granted(VIDEO_PERMISSION)) allowed++; }
        if((kinds&AUDIO)!=0) { count++; if(PALHost.granted(AUDIO_PERMISSION)) allowed++; }
        if(count==allowed) return 3;
        if(allowed>0||(Build.VERSION.SDK_INT>=34&&(kinds&(PHOTO|VIDEO))!=0&&PALHost.granted(SELECTED_PERMISSION))) return 2;
        return PALHost.context.getSharedPreferences("tkp-media-permissions",0).getBoolean("asked",false)?1:0;
    }
    private static Uri collectionURI(String volume,int kind) throws Failure {
        switch(kind) {
            case PHOTO:return MediaStore.Images.Media.getContentUri(volume);
            case VIDEO:return MediaStore.Video.Media.getContentUri(volume);
            case AUDIO:return MediaStore.Audio.Media.getContentUri(volume);
            default:throw new Failure(INVALID);
        }
    }
    private static String mediaID(String volume,int kind,String version,long id) {
        return volume+"|"+kind+"|"+version+"|"+id;
    }
    private static Uri resolveMedia(String value) throws Exception {
        String[] fields=value.split("\\|",-1);
        if(fields.length!=4||!MediaStore.getExternalVolumeNames(PALHost.context).contains(fields[0])) throw new Failure(NOT_FOUND);
        if(!MediaStore.getVersion(PALHost.context,fields[0]).equals(fields[2])) throw new Failure(STALE);
        int kind=Integer.parseInt(fields[1]); long id=Long.parseLong(fields[3]);
        if(id<0) throw new Failure(INVALID);
        Uri uri=android.content.ContentUris.withAppendedId(collectionURI(fields[0],kind),id);
        // Querying the item's actual URI verifies the current OS-visible scope,
        // including the subset selected by the user on API 34+.
        try(Cursor cursor=resolver().query(uri,new String[]{"_id"},null,null,null)) {
            if(cursor==null||!cursor.moveToFirst()) throw new Failure(DENIED);
        }
        return uri;
    }
    private static String revision(Session s) {
        StringBuilder value=new StringBuilder().append(s.revision()).append(':').append(mediaAccess(PHOTO)).append(mediaAccess(VIDEO)).append(mediaAccess(AUDIO));
        ArrayList<String> volumes=new ArrayList<>(MediaStore.getExternalVolumeNames(PALHost.context));
        java.util.Collections.sort(volumes);
        for(String volume:volumes) value.append(':').append(volume).append(':').append(MediaStore.getVersion(PALHost.context,volume)).append(':').append(MediaStore.getGeneration(PALHost.context,volume));
        return value.toString();
    }
    private static long revisionNumber(Session s) { return Integer.toUnsignedLong(revision(s).hashCode()); }
    private static int fieldIndex(Cursor c,String field) { return c.getColumnIndex(field); }
    private static String columnText(Cursor c,String field) { int index=fieldIndex(c,field); return index<0||c.isNull(index)?null:c.getString(index); }
    private static long columnLong(Cursor c,String field,long fallback) { int index=fieldIndex(c,field); return index<0||c.isNull(index)?fallback:c.getLong(index); }
    private static JSONObject mediaRow(Cursor c,String volume,int kind,String version) throws Exception {
        long id=c.getLong(c.getColumnIndexOrThrow("_id")); String identity=mediaID(volume,kind,version,id);
        Uri uri=android.content.ContentUris.withAppendedId(collectionURI(volume,kind),id);
        long modified=columnLong(c,"date_modified",-1),created=columnLong(c,"date_added",-1),
            duration=columnLong(c,"duration",-1),width=columnLong(c,"width",0),height=columnLong(c,"height",0),
            track=columnLong(c,"track",0),disc=columnLong(c,"disc_number",0);
        String title=columnText(c,"title"),artist=columnText(c,"artist"),album=columnText(c,"album"),albumArtist=columnText(c,"album_artist"),genre=columnText(c,"genre");
        int fields=(title!=null?1:0)|(artist!=null?2:0)|(album!=null?4:0)|(albumArtist!=null?8:0)|(genre!=null?16:0)|
            (duration>=0?32:0)|(width>0&&height>0?64:0)|(track>0?128:0)|(disc>0?256:0)|(created>=0?512:0)|(modified>=0?1024:0);
        JSONObject file=object("grant","media:"+identity,"url",uri.toString(),"identifier",identity,
            "name",columnText(c,"_display_name"),"mime",columnText(c,"mime_type"),"kind",1,"access",READ,
            "capabilities",FILE_OPEN,"bytes",columnLong(c,"_size",-1),"modified",modified);
        JSONObject metadata=object("fields",fields,"title",title,"artist",artist,"album",album,"albumArtist",albumArtist,"genre",genre,
            "duration",duration/1000.0,"width",width,"height",height,"track",track,"disc",disc,"created",created,"modified",modified);
        return object("identifier",identity,"kind",kind,"availability",0,"capabilities",MEDIA_QUERY|MEDIA_THUMBNAIL|MEDIA_DELETE|MEDIA_EDIT,
            "file",file,"metadata",metadata);
    }
    private static String nativeGroup(String volume,String version,int kind,String group) {
        if(group==null||group.isEmpty())return "";
        return (kind==AUDIO?"album:":"bucket:")+volume+"|"+version+"|"+group;
    }
    private static Comparator<JSONObject> mediaComparator(JSONObject query,Map<String,Integer> members) {
        Comparator<JSONObject> comparator;
        switch(query.optInt("sort")) {
            case 1: comparator=Comparator.comparing(a->a.optJSONObject("file").optString("name"),String.CASE_INSENSITIVE_ORDER); break;
            case 2: comparator=Comparator.comparingLong(a->a.optJSONObject("metadata").optLong("created")); break;
            case 3: comparator=Comparator.comparingLong(a->a.optJSONObject("metadata").optLong("modified")); break;
            case 4: comparator=Comparator.comparingInt(a->members.getOrDefault(a.optString("identifier"),0)); break;
            default: comparator=Comparator.comparing(a->a.optString("identifier"));
        }
        if(query.optBoolean("descending"))comparator=comparator.reversed();
        return comparator.thenComparing(a->a.optString("identifier"));
    }
    private static final class AssetPage {
        final Comparator<JSONObject> comparator;
        final java.util.PriorityQueue<JSONObject> items;
        final String fingerprint;
        final int limit;
        JSONObject after;
        AssetPage(JSONObject query,Comparator<JSONObject> comparator,String revision)throws Exception {
            this.comparator=comparator;
            limit=Math.min(1024,Math.max(1,query.optInt("limit",128)==0?128:query.optInt("limit",128)));
            fingerprint=hex(MessageDigest.getInstance("SHA-256").digest((revision+"|"+query.optInt("kinds")+"|"+query.optString("search")+
                "|"+query.optString("collection")+"|"+query.optInt("sort")+"|"+query.optBoolean("descending")).getBytes(StandardCharsets.UTF_8)));
            items=new java.util.PriorityQueue<>(limit+2,comparator.reversed());
            String cursor=query.optString("cursor");
            if(!cursor.isEmpty()) {
                int split=cursor.indexOf(':');
                if(split<0||!cursor.substring(0,split).equals(fingerprint))throw new Failure(STALE);
                try { after=new JSONObject(new String(android.util.Base64.decode(cursor.substring(split+1),android.util.Base64.URL_SAFE),StandardCharsets.UTF_8)); }
                catch(Exception failure){throw new Failure(STALE);}
            }
        }
        void add(JSONObject value) {
            if(after!=null&&comparator.compare(value,after)<=0)return;
            items.add(value);
            if(items.size()>limit+1)items.poll();
        }
        void finish(JSONObject reply)throws Exception {
            ArrayList<JSONObject> sorted=new ArrayList<>(items);sorted.sort(comparator);
            JSONArray output=new JSONArray();
            for(int i=0;i<Math.min(sorted.size(),limit);i++)output.put(sorted.get(i));
            reply.put("assets",output);
            if(sorted.size()>limit) {
                JSONObject last=sorted.get(limit-1);
                JSONObject key=object("identifier",last.optString("identifier"),
                    "file",object("name",last.optJSONObject("file").optString("name")),
                    "metadata",object("created",last.optJSONObject("metadata").optLong("created"),"modified",last.optJSONObject("metadata").optLong("modified")));
                reply.put("cursor",fingerprint+":"+android.util.Base64.encodeToString(key.toString().getBytes(StandardCharsets.UTF_8),android.util.Base64.URL_SAFE|android.util.Base64.NO_WRAP));
            }
        }
    }
    private static JSONObject assetQuery(Pending p,JSONObject query) throws Exception {
        JSONObject reply=new JSONObject();
        int kinds=query.optInt("kinds",7); if(kinds==0)kinds=7;
        String search=query.optString("search","").toLowerCase(java.util.Locale.ROOT);
        String collection=query.optString("collection","");
        boolean nativeCollection=collection.startsWith("album:")||collection.startsWith("bucket:");
        if(nativeCollection){
            String[] parts=collection.substring(collection.indexOf(':')+1).split("\\|",-1);
            if(parts.length!=3)throw new Failure(INVALID);
            if(!MediaStore.getExternalVolumeNames(PALHost.context).contains(parts[0]))throw new Failure(UNAVAILABLE);
            if(!MediaStore.getVersion(PALHost.context,parts[0]).equals(parts[1]))throw new Failure(STALE);
        }
        Map<String,Integer> members=new HashMap<>();
        if(!collection.isEmpty()&&!nativeCollection) {
            try(Cursor c=p.session.db.rawQuery("SELECT asset,position FROM members WHERE collection=?",new String[]{collection})) {
                while(c.moveToNext())members.put(c.getString(0),c.getInt(1));
            }
        }
        String before=revision(p.session);
        AssetPage page=new AssetPage(query,mediaComparator(query,members),before);
        Map<String,JSONObject> selectedItems=new HashMap<>();
        for(Grant grant:p.session.grants()) {
            if((grant.access&READ)==0||(grant.access&DESCENDANTS)!=0)continue;
            try {
                JSONObject file=info(grant,grant.root); String mime=file.optString("mime");
                int kind=mime.startsWith("image/")?PHOTO:mime.startsWith("video/")?VIDEO:mime.startsWith("audio/")?AUDIO:0;
                String id="grant:"+grant.id;
                if((kinds&kind)==0||nativeCollection||(!collection.isEmpty()&&!members.containsKey(id))||
                    (!search.isEmpty()&&!file.optString("name").toLowerCase(java.util.Locale.ROOT).contains(search)))continue;
                // Preserve individually granted picker items even when a cloud
                // provider uses the media authority without a MediaStore row.
                selectedItems.putIfAbsent(file.optString("url"),object("identifier",id,"kind",kind,"availability",0,
                    "capabilities",MEDIA_QUERY|MEDIA_THUMBNAIL,"file",file,"metadata",object("fields",1,"title",file.optString("name"))));
            } catch(Exception ignored) {}
        }
        for(String volume:MediaStore.getExternalVolumeNames(PALHost.context)) {
            String version=MediaStore.getVersion(PALHost.context,volume);
            for(int kind:new int[]{PHOTO,VIDEO,AUDIO}) {
                if((kinds&kind)==0)continue;
                p.check();
                String[] columns=kind==AUDIO?new String[]{"_id","_display_name","mime_type","_size","date_added","date_modified","title","artist","album","album_artist","duration","track","disc_number","genre","album_id"}:
                    kind==VIDEO?new String[]{"_id","_display_name","mime_type","_size","date_added","date_modified","title","duration","width","height","bucket_id"}:
                    new String[]{"_id","_display_name","mime_type","_size","date_added","date_modified","title","width","height","bucket_id"};
                try(Cursor cursor=resolver().query(collectionURI(volume,kind),columns,"is_pending=0 AND is_trashed=0",null,"_id ASC",p.cancellation)){
                    if(cursor==null)continue;
                    while(cursor.moveToNext()){
                        p.check();
                        if(nativeCollection&&!collection.equals(nativeGroup(volume,version,kind,columnText(cursor,kind==AUDIO?"album_id":"bucket_id"))))continue;
                        JSONObject item=mediaRow(cursor,volume,kind,version);
                        if(!collection.isEmpty()&&!nativeCollection&&!members.containsKey(item.optString("identifier")))continue;
                        JSONObject metadata=item.getJSONObject("metadata"),file=item.getJSONObject("file");
                        selectedItems.remove(file.optString("url"));
                        if(!search.isEmpty()&&!(file.optString("name")+" "+metadata.optString("title")+" "+metadata.optString("artist")+" "+metadata.optString("album")).toLowerCase(java.util.Locale.ROOT).contains(search))continue;
                        page.add(item);
                    }
                }catch(SecurityException ignored){/* this media class is inaccessible */}
            }
        }
        for(JSONObject selected:selectedItems.values())page.add(selected);
        if(!before.equals(revision(p.session)))throw new Failure(STALE);
        page.finish(reply);reply.put("revision",revisionNumber(p.session));return reply;
    }
    private static JSONObject collectionQuery(Pending p,JSONObject query)throws Exception {
        String before=revision(p.session);
        List<JSONObject> items=new ArrayList<>();
        try(Cursor c=p.session.db.rawQuery("SELECT id,name,kind FROM collections ORDER BY name,id",null)){
            while(c.moveToNext())items.add(object("identifier",c.getString(0),"name",c.getString(1),"kind",c.getInt(2),"capabilities",MEDIA_COLLECTIONS,"owned",true));
        }
        int kinds=query.optInt("kinds",7);if(kinds==0)kinds=7;
        Set<String> seen=new HashSet<>();
        for(String volume:MediaStore.getExternalVolumeNames(PALHost.context)){
            String version=MediaStore.getVersion(PALHost.context,volume);
            for(int kind:new int[]{PHOTO,VIDEO,AUDIO}){
                if((kinds&kind)==0)continue;
                String group=kind==AUDIO?"album_id":"bucket_id",name=kind==AUDIO?"album":"bucket_display_name";
                try(Cursor c=resolver().query(collectionURI(volume,kind),new String[]{group,name},"is_pending=0 AND is_trashed=0",null,null,p.cancellation)){
                    if(c==null)continue;
                    while(c.moveToNext()){
                        p.check();String id=nativeGroup(volume,version,kind,c.getString(0));String title=c.getString(1);
                        if(id.isEmpty()||title==null||!seen.add(id))continue;
                        items.add(object("identifier",id,"name",title,"kind",0,"capabilities",MEDIA_QUERY,"owned",false));
                    }
                }catch(SecurityException ignored){}
            }
        }
        if(!before.equals(revision(p.session)))throw new Failure(STALE);
        String search=query.optString("search").toLowerCase(java.util.Locale.ROOT);
        if(!search.isEmpty())items.removeIf(i->!i.optString("name").toLowerCase(java.util.Locale.ROOT).contains(search));
        items.sort(Comparator.<JSONObject,String>comparing(i->i.optString("name"),String.CASE_INSENSITIVE_ORDER).thenComparing(i->i.optString("identifier")));
        JSONObject result=new JSONObject();result.put("collections",page(items,query,result,hex(MessageDigest.getInstance("SHA-256").digest((before+"|"+search+"|"+kinds).getBytes(StandardCharsets.UTF_8)))));return result;
    }
    private static Uri assetUri(Session s,String id,int required) throws Exception {
        if(id.startsWith("grant:")) {
            Grant grant=s.grant(id.substring(6));
            if((grant.access&required)!=required) throw new Failure(DENIED);
            return grant.root;
        }
        return resolveMedia(id);
    }
    private static JSONObject mutateCollection(Pending p,JSONObject data) throws Exception {
        Session s=p.session; int op=data.getInt("operation");
        String collection=data.optString("collection"), asset=data.optString("asset"),name=data.optString("name");
        if(collection.startsWith("album:")||collection.startsWith("bucket:"))throw new Failure(UNSUPPORTED);
        JSONObject result=new JSONObject(); s.db.beginTransaction();
        try {
            switch(op) {
                case 10: {
                    if(name.isEmpty()||data.optInt("collectionKind")>1) throw new Failure(INVALID);
                    collection=UUID.randomUUID().toString(); s.db.execSQL("INSERT INTO collections VALUES(?,?,?)",new Object[]{collection,name,data.optInt("collectionKind")}); break;
                }
                case 11: case 12: {
                    if(collection.isEmpty()) throw new Failure(INVALID);
                    if(op==12) { if(s.db.delete("collections","id=?",new String[]{collection})==0) throw new Failure(NOT_FOUND); }
                    else { if(name.isEmpty()) throw new Failure(INVALID); ContentValues v=new ContentValues();v.put("name",name);if(s.db.update("collections",v,"id=?",new String[]{collection})==0) throw new Failure(NOT_FOUND); }
                    break;
                }
                case 13: case 14: case 15: {
                    if(collection.isEmpty()||asset.isEmpty()) throw new Failure(INVALID);
                    if(op!=14) assetUri(s,asset,READ);
                    ArrayList<String> values=new ArrayList<>();
                    try(Cursor c=s.db.rawQuery("SELECT asset FROM members WHERE collection=? ORDER BY position",new String[]{collection})) { while(c.moveToNext()) values.add(c.getString(0)); }
                    boolean existed=values.remove(asset);
                    if(op==13) values.add(asset);
                    else if(op==15) { if(!existed) throw new Failure(NOT_FOUND); values.add(Math.min(Math.max(0,data.optInt("index")),values.size()),asset); }
                    s.db.delete("members","collection=?",new String[]{collection});
                    for(int i=0;i<values.size();i++) s.db.execSQL("INSERT INTO members VALUES(?,?,?)",new Object[]{collection,values.get(i),i});
                    break;
                }
                default: throw new Failure(UNSUPPORTED);
            }
            s.change(); s.db.setTransactionSuccessful();
        } finally { s.db.endTransaction(); }
        return result;
    }
    private static JSONObject mediaOperation(Pending p,JSONObject input) throws Exception {
        int op=input.getInt("operation");
        JSONObject query=input.optJSONObject("query"); if(query==null) query=new JSONObject();
        switch(op) {
            case 0:return assetQuery(p,query);
            case 1:return collectionQuery(p,query);
            case 5:return object("revision",revisionNumber(p.session));
            case 6: {
                Uri uri=assetUri(p.session,input.getString("asset"),READ);
                int w=input.optInt("width"),h=input.optInt("height");
                if(w<=0||h<=0||w>2048||h>2048) throw new Failure(INVALID);
                Bitmap bitmap=resolver().loadThumbnail(uri,new Size(w,h),p.cancellation);
                try { ByteArrayOutputStream out=new ByteArrayOutputStream(); if(!bitmap.compress(Bitmap.CompressFormat.JPEG,85,out)) throw new Failure(IO_ERROR); return object("thumbnail",PALHost.base64(out.toByteArray()),"thumbnailMime","image/jpeg"); }
                finally { bitmap.recycle(); }
            }
            case 7: {
                if(input.optJSONObject("destination")!=null)throw new Failure(UNSUPPORTED);
                JSONObject file=input.optJSONObject("file"); authorized(p.session,file,READ);
                Uri source=url(file); String mime=resolver().getType(source);
                if(mime==null) throw new Failure(UNSUPPORTED);
                int kind=mime.startsWith("image/")?PHOTO:mime.startsWith("video/")?VIDEO:mime.startsWith("audio/")?AUDIO:0;
                if(kind==0) throw new Failure(UNSUPPORTED);
                ContentValues values=new ContentValues(); values.put("mime_type",mime);
                values.put("_display_name",validName(input.optString("name",info(authorized(p.session,file,READ),source).optString("name"))));
                values.put("is_pending",1);
                Uri target=resolver().insert(collectionURI(MediaStore.VOLUME_EXTERNAL_PRIMARY,kind),values);
                if(target==null) throw new Failure(UNAVAILABLE);
                try {
                    copy(p,source,target); p.check();
                    values.clear(); values.put("is_pending",0);
                    if(resolver().update(target,values,null,null)!=1) throw new Failure(IO_ERROR);
                } catch(Exception failure) { resolver().delete(target,null,null); throw failure; }
                p.session.change(); return new JSONObject();
            }
            case 8: case 9: {
                String id=input.getString("asset");
                if(id.startsWith("grant:")) throw new Failure(UNSUPPORTED);
                Uri uri=assetUri(p.session,id,READ);
                try { mutateNative(op,uri,input); p.session.change(); return new JSONObject(); }
                catch(SecurityException denied) {
                    PendingIntent intent=op==8?MediaStore.createDeleteRequest(resolver(),java.util.Collections.singleton(uri)):
                        MediaStore.createWriteRequest(resolver(),java.util.Collections.singleton(uri));
                    p.operation=input;p.consentURI=uri;
                    launchConsent(p,intent); return null;
                }
            }
            case 10:case 11:case 12:case 13:case 14:case 15:return mutateCollection(p,input);
            default:throw new Failure(UNSUPPORTED);
        }
    }
    private static void mutateNative(int op,Uri uri,JSONObject input) throws Exception {
        if(op==8) { if(resolver().delete(uri,null,null)==0) throw new Failure(NOT_FOUND); return; }
        JSONObject metadata=input.optJSONObject("metadata");
        if(metadata==null) throw new Failure(INVALID);
        // MediaStore can update the display title on providers that allow it.
        // Embedded audio tags remain the media file provider's responsibility.
        int fields=metadata.optInt("fields");if(fields!=1) throw new Failure(UNSUPPORTED);
        ContentValues values=new ContentValues();values.put("title",metadata.optString("title"));
        if(resolver().update(uri,values,null,null)==0) throw new Failure(UNSUPPORTED);
    }
    private static int activityCode(Pending p) throws Failure {
        for(int i=0;i<4095;i++) {
            int code=0x7000+Math.floorMod(nextCode.getAndIncrement(),0x0fff);
            if(activities.putIfAbsent(code,p)==null) return code;
        }
        throw new Failure(UNAVAILABLE);
    }
    private static void launchConsent(Pending p,PendingIntent intent) throws Exception {
        p.check();
        Activity activity=PALHost.activity;
        if(activity==null) throw new Failure(UNAVAILABLE);
        int code=activityCode(p);
        p.awaitingInteraction=true;
        activity.runOnUiThread(()->{
            if(p.cancellation.isCanceled()) { activities.remove(code,p);return; }
            try { activity.startIntentSenderForResult(intent.getIntentSender(),code,null,0,0,0); }
            catch(Exception e) { activities.remove(code,p);p.finish(UNAVAILABLE,null); }
        });
    }
    private static void launchPicker(Pending p,JSONObject configuration) throws Exception {
        p.check();
        Activity activity=PALHost.activity; if(activity==null) throw new Failure(UNAVAILABLE);
        int kind=configuration.getInt("kind");
        boolean multiple=configuration.optBoolean("multiple"); int requested=configuration.optInt("access",READ);
        if(kind<0||kind>6||kind==1&&multiple) throw new Failure(INVALID);
        JSONArray types=configuration.optJSONArray("types");
        ArrayList<String> mime=new ArrayList<>();
        if(types!=null) for(int i=0;i<types.length();i++) mime.add(types.getString(i));
        if(kind==3) mime.add("image/*"); else if(kind==4) mime.add("video/*"); else if(kind==5) mime.add("audio/*"); else if(kind==6) {mime.add("image/*");mime.add("video/*");}
        Intent intent=null;
        if((kind==3||kind==4||kind==6)&&(requested&WRITE)==0 && (!multiple||Build.VERSION.SDK_INT>=33)) {
            Intent photo=new Intent(MediaStore.ACTION_PICK_IMAGES).setType(kind==3?"image/*":kind==4?"video/*":"*/*");
            if(photo.resolveActivity(activity.getPackageManager())!=null) {
                if(multiple) photo.putExtra(MediaStore.EXTRA_PICK_IMAGES_MAX,Math.min(64,MediaStore.getPickImagesMaxLimit()));
                intent=photo;
            }
        }
        if(intent==null) {
            if(kind==2) intent=new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE);
            else {
                intent=new Intent(kind==1?Intent.ACTION_CREATE_DOCUMENT:Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE);
                intent.setType(mime.size()==1?mime.get(0):"*/*");
                if(kind==1) intent.putExtra(Intent.EXTRA_TITLE,configuration.optString("name"));
                else intent.putExtra(Intent.EXTRA_ALLOW_MULTIPLE,multiple);
                if(mime.size()>1) intent.putExtra(Intent.EXTRA_MIME_TYPES,mime.toArray(new String[0]));
            }
        }
        if(kind==1) requested|=WRITE;
        configuration.put("access",requested);p.operation=configuration;
        intent.addFlags(intentFlags(requested)|Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION);
        final Intent chosen=intent; int code=activityCode(p); p.awaitingInteraction=true;
        activity.runOnUiThread(()->{
            if(p.cancellation.isCanceled()) { activities.remove(code,p);return; }
            try { activity.startActivityForResult(chosen,code); }
            catch(Exception e) { activities.remove(code,p);p.finish(UNAVAILABLE,null); }
        });
    }
    private static volatile Pending permissionRequest;
    private static void requestPermission(Pending p,int kinds) throws Exception {
        Activity activity=PALHost.activity;if(activity==null) throw new Failure(UNAVAILABLE);
        if(permissionRequest!=null) throw new Failure(CONFLICT);
        ArrayList<String> names=new ArrayList<>();
        if(Build.VERSION.SDK_INT<33) names.add(Manifest.permission.READ_EXTERNAL_STORAGE);
        else {
            if((kinds&PHOTO)!=0) names.add(IMAGE_PERMISSION);
            if((kinds&VIDEO)!=0) names.add(VIDEO_PERMISSION);
            if((kinds&AUDIO)!=0) names.add(AUDIO_PERMISSION);
            if(Build.VERSION.SDK_INT>=34&&(kinds&(PHOTO|VIDEO))!=0) names.add(SELECTED_PERMISSION);
        }
        names.removeIf(PALHost::granted);
        if(names.isEmpty()) { p.finish(SUCCESS,object("revision",revisionNumber(p.session)));return; }
        permissionRequest=p; p.operation=object("kinds",kinds); p.awaitingInteraction=true;
        PALHost.context.getSharedPreferences("tkp-media-permissions",0).edit().putBoolean("asked",true).apply();
        activity.runOnUiThread(()->{
            try { activity.requestPermissions(names.toArray(new String[0]),PERMISSION_CODE); }
            catch(Exception failure) { permissionRequest=null;p.finish(UNAVAILABLE,null); }
        });
    }
    static boolean permissionResult(int code) {
        if(code!=PERMISSION_CODE) return false;
        Pending p=permissionRequest; permissionRequest=null;
        if(p!=null) {
            int kinds=p.operation.optInt("kinds"),state=mediaAccess(kinds);
            PALHost.emit("media.access","kinds",kinds,"access",state);
            p.finish(state==1?DENIED:SUCCESS,null);
            notifyChanged(p.session);
        }
        return true;
    }
    static boolean activityResult(int code,int result,Intent data) {
        Pending p=activities.remove(code);if(p==null)return false;
        p.awaitingInteraction=false;
        if(result!=Activity.RESULT_OK){p.finish(CANCELED,null);return true;}
        worker.execute(()->{
            try {
                p.check();
                if(p.consentURI!=null) {
                    if(p.operation.getInt("operation")==9) mutateNative(9,p.consentURI,p.operation);
                    p.session.change(); p.finish(SUCCESS,null); notifyChanged(p.session); return;
                }
                if(data==null) throw new Failure(CANCELED);
                ArrayList<Uri> uris=new ArrayList<>();
                if(data.getClipData()!=null) for(int i=0;i<data.getClipData().getItemCount();i++) {
                    Uri uri=data.getClipData().getItemAt(i).getUri();if(uri!=null)uris.add(uri);
                }
                else if(data.getData()!=null) uris.add(data.getData());
                if(uris.isEmpty()) throw new Failure(CANCELED);
                JSONArray items=new JSONArray(); ArrayList<Grant> issued=new ArrayList<>();
                try {
                    for(Uri uri:uris) {
                        p.check(); Grant grant=newGrant(p.session,uri,data.getFlags(),p.operation.optInt("access",READ));
                        issued.add(grant);items.put(info(grant,grant.root));
                    }
                } catch(Exception failure) { for(Grant grant:issued)p.session.temporary.remove(grant.id);throw failure; }
                p.session.change();p.finish(SUCCESS,object("items",items));notifyChanged(p.session);
            } catch(Exception failure){finishFailure(p,failure);}
        });
        return true;
    }
    private static void finishFailure(Pending p,Exception failure) {
        int outcome=failure instanceof Failure?((Failure)failure).outcome:
            failure instanceof android.os.OperationCanceledException?CANCELED:
            failure instanceof SecurityException?DENIED:
            failure instanceof java.io.FileNotFoundException?NOT_FOUND:
            failure instanceof JSONException||failure instanceof IllegalArgumentException?INVALID:IO_ERROR;
        p.finish(outcome,null);
    }
    private static android.database.ContentObserver observer;
    private static void observe() {
        if(observer!=null)return;
        observer=new android.database.ContentObserver(PALHost.main) {
            @Override public void onChange(boolean selfChange) { Session s=session;if(s!=null&&mediaStarted)worker.execute(()->notifyChanged(s)); }
        };
        resolver().registerContentObserver(MediaStore.Files.getContentUri("external"),true,observer);
    }
    private static void unobserve() { if(observer!=null){resolver().unregisterContentObserver(observer);observer=null;} }
    private static void notifyChanged(Session s) {
        if(s==session&&mediaStarted) {
            try { PALHost.emit("media.changed","revision",Long.toString(revisionNumber(s))); } catch(Exception ignored) {}
        }
    }
    static void foreground() {
        Session s=session;if(s==null||!mediaStarted)return;
        for(int kinds:new int[]{PHOTO,VIDEO,AUDIO})PALHost.emit("media.access","kinds",kinds,"access",mediaAccess(kinds));
        worker.execute(()->notifyChanged(s));
    }
    static JSONObject command(String op,JSONObject input) throws Exception {
        String channel=op.startsWith("library.")?"media":"files";
        switch(op) {
            case "files.start":case "library.start": {
                String app=input.getString("application"),path=new File(input.getString("directory")).getCanonicalPath();
                if(session==null)session=new Session(app,path);
                else if(!session.app.equals(app)||!session.path.equals(path))return PALHost.result(INVALID);
                if(channel.equals("files")) {if(filesStarted)return PALHost.result(INVALID);filesStarted=true;}
                else {if(mediaStarted)return PALHost.result(INVALID);mediaStarted=true;observe();}
                return PALHost.result(SUCCESS);
            }
            case "files.stop":case "library.stop":
                stop(channel);return PALHost.result(SUCCESS);
            case "library.access":return PALHost.result(SUCCESS,"access",mediaAccess(input.optInt("kinds",7)));
            case "files.capabilities":return PALHost.result(SUCCESS,"capabilities",FILE_OPEN|FILE_LIST|FILE_CREATE|FILE_RENAME|FILE_COPY|FILE_MOVE|FILE_DELETE|FILE_PERSIST|FILE_PICK|FILE_MATERIALIZE);
            case "library.capabilities":return PALHost.result(SUCCESS,"capabilities",MEDIA_QUERY|MEDIA_THUMBNAIL|MEDIA_IMPORT|MEDIA_DELETE|MEDIA_EDIT|MEDIA_COLLECTIONS|MEDIA_CHANGES);
            case "files.cancel":case "library.cancel": {
                Pending p=pending.get(channel+":"+input.getString("request"));
                if(p!=null){p.cancellation.cancel();if(p.awaitingInteraction)p.finish(CANCELED,null);}
                return PALHost.result(SUCCESS);
            }
        }
        Session s=session;if(s==null||(channel.equals("files")?!filesStarted:!mediaStarted))return PALHost.result(INVALID);
        if(op.equals("files.openReference")||op.equals("library.open")) {
            int mode=input.getInt("mode"),required=mode==0?READ:mode==1?WRITE:mode==2?READ|WRITE:0;
            if(required==0)return PALHost.result(INVALID);
            Uri uri;
            if(op.equals("library.open")) uri=assetUri(s,input.getString("asset"),required);
            else {
                JSONObject ref=input.getJSONObject("reference");String grant=ref.getString("grant");
                if(grant.startsWith("media:")) { uri=assetUri(s,grant.substring(6),required);if(!uri.equals(url(ref)))throw new Failure(DENIED); }
                else { authorized(s,ref,required);uri=url(ref); }
            }
            return DeviceServices.fileOpen(object("url",uri.toString(),"mode",mode));
        }
        if(!op.equals("files.pick")&&!op.equals("files.perform")&&!op.equals("library.perform"))return PALHost.result(UNSUPPORTED);
        Pending p=new Pending(channel,input.getString("request"),s);
        if(pending.putIfAbsent(p.key,p)!=null)return PALHost.result(INVALID);
        worker.execute(()->{
            try {
                p.check(); JSONObject reply;
                if(op.equals("files.pick")) {launchPicker(p,input);return;}
                if(op.equals("library.perform")&&input.getInt("operation")==16){requestPermission(p,input.optInt("kinds",7));return;}
                if(op.equals("files.perform")) reply=fileOperation(p,input);
                else reply=mediaOperation(p,input);
                if(reply!=null) {
                    if(channel.equals("media"))reply.put("revision",revisionNumber(s));
                    else if(input.optInt("operation")>=2&&input.optInt("operation")<=10)s.change();
                    p.finish(SUCCESS,reply);
                    if((channel.equals("media")&&input.optInt("operation")>=7)||
                        (channel.equals("files")&&input.optInt("operation")>=2&&input.optInt("operation")<=10))notifyChanged(s);
                }
            } catch(Exception failure){finishFailure(p,failure);}
        });
        return PALHost.result(SUCCESS);
    }
    private static void stop(String channel) {
        for(Pending p:pending.values())if(p.channel.equals(channel)){p.cancellation.cancel();if(p.awaitingInteraction)p.finish(CANCELED,null);}
        if(channel.equals("files"))filesStarted=false;
        else {mediaStarted=false;unobserve();}
        if(!filesStarted&&!mediaStarted&&session!=null) {
            Session old=session;session=null;worker.execute(old.db::close);
        }
    }
    static void shutdown() {stop("files");stop("media");activities.clear();permissionRequest=null;}
}

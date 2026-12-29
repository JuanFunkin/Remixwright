import json,struct,io,numpy as np
from PIL import Image
def quat(q):
    x,y,z,w=q
    return np.array([[1-2*(y*y+z*z),2*(x*y-z*w),2*(x*z+y*w)],[2*(x*y+z*w),1-2*(x*x+z*z),2*(y*z-x*w)],[2*(x*z-y*w),2*(y*z+x*w),1-2*(x*x+y*y)]])
def load(path):
    d=open(path,'rb').read(); n=struct.unpack_from('<I',d,12)[0]; j=json.loads(d[20:20+n]); blob=d[28+n:]
    def acc(i):
        a=j['accessors'][i]; v=j['bufferViews'][a['bufferView']]
        k={5126:np.float32,5123:np.uint16,5125:np.uint32,5121:np.uint8}[a['componentType']]
        w={'SCALAR':1,'VEC2':2,'VEC3':3,'VEC4':4}[a['type']]
        off=v.get('byteOffset',0)+a.get('byteOffset',0); st=v.get('byteStride',0); es=np.dtype(k).itemsize*w
        if st and st!=es:
            raw=np.frombuffer(blob,np.uint8,(a['count']-1)*st+es,off)
            return np.stack([np.frombuffer(raw[r*st:r*st+es].tobytes(),k) for r in range(a['count'])])
        return np.frombuffer(blob,k,a['count']*w,off).reshape(a['count'],w)
    def mat(i):
        m=j['materials'][i]; p=m.get('pbrMetallicRoughness',{})
        img=None
        if 'baseColorTexture' in p:
            v=j['bufferViews'][j['images'][j['textures'][p['baseColorTexture']['index']]['source']]['bufferView']]
            img=Image.open(io.BytesIO(blob[v.get('byteOffset',0):v.get('byteOffset',0)+v['byteLength']])).convert('RGBA')
        f=np.array(p.get('baseColorFactor',[1,1,1,1]),float)
        srgb=np.where(f[:3]<=0.0031308,f[:3]*12.92,1.055*f[:3]**(1/2.4)-0.055)
        return dict(index=i,image=img,color=(srgb*255).round().astype(int),alpha=m.get('alphaMode','OPAQUE'))
    mats=[mat(i) for i in range(len(j['materials']))]
    out=[]
    def walk(i,M,t):
        nd=j['nodes'][i]
        if 'matrix' in nd:
            m=np.array(nd['matrix']).reshape(4,4).T; L,l=m[:3,:3],m[:3,3]
        else:
            L=quat(nd.get('rotation',[0,0,0,1]))@np.diag(nd.get('scale',[1,1,1])); l=np.array(nd.get('translation',[0,0,0]),float)
        M2,t2=M@L,M@l+t
        if 'mesh' in nd:
            for p in j['meshes'][nd['mesh']]['primitives']:
                P=acc(p['attributes']['POSITION']).astype(float)@M2.T+t2
                U=acc(p['attributes']['TEXCOORD_0']).astype(float) if 'TEXCOORD_0' in p['attributes'] else np.zeros((len(P),2))
                I=acc(p['indices']).reshape(-1,3).astype(int) if 'indices' in p else np.arange(len(P)).reshape(-1,3)
                out.append(dict(name=nd.get('name'),P=P,U=U,I=I,mat=mats[p['material']]))
        for c in nd.get('children',[]): walk(c,M2,t2)
    for r in j['scenes'][j.get('scene',0)]['nodes']: walk(r,np.eye(3),np.zeros(3))
    return out

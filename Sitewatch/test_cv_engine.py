import time
import unittest
import numpy as np
from cv_engine import Engine, Rules, Person

class Array:
    def __init__(self,a): self.a=np.asarray(a)
    def cpu(self): return self
    def numpy(self): return self.a
    def int(self): return self
class Boxes:
    def __init__(self,ids):
        self.ids=ids; self.id=Array(ids) if ids else None
        self.xyxy=Array([[10,10,50,110] for _ in ids]); self.conf=Array([.9]*len(ids))
    def __len__(self): return len(self.ids)
class Result:
    def __init__(self,ids): self.boxes=Boxes(ids); self.keypoints=None
    def plot(self,labels=True): return np.zeros((120,120,3),dtype=np.uint8)

class Tests(unittest.TestCase):
    def setUp(self):
        self.e=Engine(); self.wall=time.time(); self.image=np.zeros((120,120,3),dtype=np.uint8)
    def update(self,ids,t): self.e.update(self.image,Result(ids),t,self.wall+t)
    def test_count_dwell_exit_and_crop(self):
        for i in (1,2,3):
            self.update(list(range(1,i+1)),i)
            self.assertEqual(self.e.state()['count'],i)
        person=self.e.tracks[1]
        self.assertEqual(person.last-person.first,2)
        self.assertTrue(self.e.photos[person.photo][1].startswith(b'\xff\xd8'))
        self.update([],7)
        self.assertEqual(len(self.e.completed),3)
        self.assertEqual(next(p for p in self.e.completed if p['id']==person.id)['dwell'],2)
    def test_camera_gap(self):
        self.update([1],1); self.e.reset()
        self.assertEqual(self.e.completed[0]['status'],'camera gap')
        self.assertIsNone(self.e.last_frame)
    def test_stillness(self):
        e=Engine(Rules(still_seconds=2)); p=Person('x',0,0,0,0)
        xy=np.zeros((17,2)); xy[[5,6]]=[[20,20],[30,20]]; xy[[11,12]]=[[20,50],[30,50]]
        for t in (0,1,2): flags,_=e.motion(p,xy,np.ones(17),[0,0,50,100],t)
        self.assertIn('stillness',flags)
    def test_fall(self):
        e=Engine(); p=Person('x',0,0,0,0)
        xy=np.zeros((17,2)); xy[[5,6]]=[[20,20],[30,20]]; xy[[11,12]]=[[20,50],[30,50]]
        e.motion(p,xy,np.ones(17),[0,0,50,100],0)
        xy[[11,12]]=[[60,20],[70,20]]
        for t in (.5,1.2): flags,_=e.motion(p,xy,np.ones(17),[0,0,100,50],t)
        self.assertIn('possible fall',flags)
    def test_irregular(self):
        e=Engine(); p=Person('x',0,0,0,0)
        xy=np.zeros((17,2)); xy[[5,6]]=[[20,20],[30,20]]; xy[[11,12]]=[[20,50],[30,50]]
        for t,offset in ((0,0),(.5,30),(1,0)):
            flags,_=e.motion(p,xy+[offset,0],np.ones(17),[0,0,50,100],t)
        self.assertIn('irregular movement',flags)
if __name__=='__main__': unittest.main()

"""Sitewatch G3: pretrained pose tracking and configurable temporal rules."""
from collections import deque
from dataclasses import dataclass, field
import math
import time
import uuid
import cv2
import numpy as np

@dataclass
class Rules:
    still_seconds: float = 5.0
    still_speed: float = 0.12  # body lengths/sec
    irregular_speed: float = 1.5
    irregular_turns: int = 3
    fall_hold: float = 0.6
    fall_window: float = 2.5
    lost_seconds: float = 3.0
    max_motion_gap: float = 1.4
    keypoint_conf: float = 0.35
    history_seconds: float = 600.0

@dataclass
class Person:
    id: str
    first: float
    last: float
    first_wall: float
    last_wall: float
    photo: str | None = None
    best_conf: float = 0.0
    confidence: float = 0.0
    previous: tuple | None = None
    still_since: float | None = None
    upright_at: float | None = None
    horizontal_since: float | None = None
    fall_candidate: bool = False
    flags: set = field(default_factory=set)
    ever: set = field(default_factory=set)
    vectors: deque = field(default_factory=deque)

class Engine:
    def __init__(self, rules=None):
        self.rules = rules or Rules()
        self.tracks = {}
        self.events = deque(maxlen=80)
        self.completed = deque(maxlen=40)
        self.session = uuid.uuid4().hex[:8]
        self.photos = {}
        self.count = 0
        self.untracked = 0
        self.last_frame = None
        self.visible = set()
        self.last_wall = None
        self.annotated = None

    def event(self, kind, p, wall):
        self.events.appendleft(dict(type=kind, person=p.id, time=wall,
                                    dwell=round(p.last-p.first, 1), photo=p.photo))

    def capture(self, frame, box, p, force=False):
        h,w = frame.shape[:2]
        x1,y1,x2,y2 = map(int, box)
        x1,x2 = max(0,x1), min(w,x2)
        y1,y2 = max(0,y1), min(h,y2)
        if x2<=x1 or y2<=y1: return
        if not force and p.photo and p.confidence <= p.best_conf + .08: return
        crop = frame[y1:y2,x1:x2]
        if crop.size == 0: return
        factor = min(1, 240/max(crop.shape[:2]))
        if factor < 1: crop = cv2.resize(crop, None, fx=factor, fy=factor)
        ok, data = cv2.imencode('.jpg',crop,[cv2.IMWRITE_JPEG_QUALITY,80])
        if ok:
            key = uuid.uuid4().hex
            self.photos[key] = (p.last, data.tobytes())
            p.photo = key
            p.best_conf = p.confidence

    def record(self,p,now,visible):
        return dict(id=p.id, entry=p.first_wall, last_seen=p.last_wall,
                    dwell=round(p.last-p.first,1), visible=visible,
                    status='visible' if visible else 'temporarily missing',
                    confidence=round(p.confidence,3), flags=sorted(p.flags),
                    history_flags=sorted(p.ever), photo=p.photo)

    def finish(self, track, reason='exit inferred'):
        p=self.tracks.pop(track)
        row=self.record(p,p.last,False)
        row.update(status=reason,exit=p.last_wall)
        self.completed.appendleft(row)
        self.event(reason,p,p.last_wall)

    def reset(self,reason='camera gap'):
        for track in list(self.tracks): self.finish(track,reason)
        self.session=uuid.uuid4().hex[:8]
        self.visible=set(); self.count=0; self.untracked=0
        self.last_frame=None; self.annotated=None

    def motion(self,p,xy,conf,box,now):
        r=self.rules
        flags=set()
        valid=conf >= r.keypoint_conf
        if not all(valid[i] for i in (5,6,11,12)):
            p.previous=None; p.still_since=None; p.vectors.clear()
            p.horizontal_since=None; p.fall_candidate=False; p.upright_at=None
            return flags, False
        shoulder=xy[[5,6]].mean(0); hip=xy[[11,12]].mean(0)
        torso=hip-shoulder
        length=max(float(np.linalg.norm(torso)), 5.0)
        angle=math.degrees(math.atan2(abs(float(torso[0])),abs(float(torso[1]))+1e-6))
        x1,y1,x2,y2=box
        aspect=(x2-x1)/max(1,y2-y1)
        horizontal=angle>=55 and aspect>=0.85
        upright=angle<=30 and aspect<0.95
        if p.previous is not None and now-p.previous[0]>r.max_motion_gap:
            p.previous=None; p.still_since=None; p.vectors.clear()
            p.horizontal_since=None; p.fall_candidate=False; p.upright_at=None
        if upright: p.upright_at=now
        if horizontal:
            if p.horizontal_since is None:
                p.horizontal_since=now
                p.fall_candidate=p.upright_at is not None and now-p.upright_at<=r.fall_window
            if p.fall_candidate and now-p.horizontal_since>=r.fall_hold:
                flags.add('possible fall')
        else:
            p.horizontal_since=None; p.fall_candidate=False
        if p.previous is not None:
            prev_t,prev_xy,prev_valid,prev_hip,prev_len=p.previous
            dt=now-prev_t
            common=valid & prev_valid
            scale=max(5.0,(length+prev_len)/2)
            if dt>0 and common.sum()>=5:
                speed=float(np.median(np.linalg.norm(xy[common]-prev_xy[common],axis=1)))/(scale*dt)
                vec=(hip-prev_hip)/(scale*dt)
                v=float(np.linalg.norm(vec))
                if speed<=r.still_speed and not horizontal:
                    if p.still_since is None: p.still_since=prev_t
                    if now-p.still_since>=r.still_seconds: flags.add('stillness')
                else: p.still_since=None
                p.vectors.append((now,vec,v))
                while p.vectors and now-p.vectors[0][0]>3: p.vectors.popleft()
                moving=[z for _,z,s in p.vectors if s>.35]
                turns=sum(float(np.dot(a,b)/(np.linalg.norm(a)*np.linalg.norm(b)))<-.15
                          for a,b in zip(moving,moving[1:]))
                if not horizontal and (sum(s>=r.irregular_speed for _,_,s in p.vectors)>=2 or turns>=r.irregular_turns):
                    flags.add('irregular movement')
            else: p.still_since=None
        p.previous=(now,xy.copy(),valid.copy(),hip.copy(),length)
        return flags, True

    def update(self,frame,result,now,wall):
        r=self.rules
        self.last_frame=now; self.last_wall=wall
        boxes=result.boxes
        n=len(boxes) if boxes is not None else 0
        self.count=n; self.visible=set(); self.untracked=0
        if n:
            coords=boxes.xyxy.cpu().numpy(); scores=boxes.conf.cpu().numpy()
            ids=boxes.id.int().cpu().numpy() if boxes.id is not None else [None]*n
            points=result.keypoints
            kxy=points.xy.cpu().numpy() if points is not None else None
            kc=points.conf.cpu().numpy() if points is not None and points.conf is not None else None
            for i, raw in enumerate(ids):
                if raw is None: self.untracked+=1; continue
                track=int(raw); self.visible.add(track)
                if track in self.tracks and now-self.tracks[track].last>r.lost_seconds:
                    self.finish(track)
                fresh=track not in self.tracks
                if fresh: self.tracks[track]=Person(f'{self.session}-{track}-{uuid.uuid4().hex[:4]}',now,now,wall,wall)
                p=self.tracks[track]; p.last=now; p.last_wall=wall; p.confidence=float(scores[i])
                self.capture(frame,coords[i],p)
                flags=set()
                if kxy is not None and kc is not None:
                    flags,_=self.motion(p,kxy[i],kc[i],coords[i],now)
                else:
                    p.previous=None; p.still_since=None; p.vectors.clear()
                    p.horizontal_since=None; p.fall_candidate=False; p.upright_at=None
                if fresh: self.event('entry',p,wall)
                new=flags-p.flags
                if new: self.capture(frame,coords[i],p,True)
                for flag in sorted(new): self.event(flag,p,wall)
                p.flags=flags; p.ever.update(flags)
        for track in list(self.tracks):
            if track not in self.visible:
                if now-self.tracks[track].last>r.lost_seconds: self.finish(track)
        annotated=result.plot(labels=True)
        ok,data=cv2.imencode('.jpg',annotated,[cv2.IMWRITE_JPEG_QUALITY,75])
        if ok: self.annotated=data.tobytes()
        self.prune(now)

    def prune(self,now):
        active={p.photo for p in self.tracks.values()}
        self.photos={k:v for k,v in self.photos.items() if k in active or now-v[0]<self.rules.history_seconds}
        # Keep photo memory bounded, retaining active portraits.
        for k in sorted(self.photos,key=lambda k:self.photos[k][0]):
            if len(self.photos)<=160: break
            if k not in active: del self.photos[k]
        cutoff=time.time()-self.rules.history_seconds
        self.events=deque((e for e in self.events if e['time']>=cutoff),maxlen=80)
        self.completed=deque((e for e in self.completed if e['last_seen']>=cutoff),maxlen=40)

    def state(self):
        active=[self.record(p,p.last,t in self.visible) for t,p in self.tracks.items()]
        return dict(count=self.count,untracked=self.untracked,people=active,
                    completed=list(self.completed),events=list(self.events),last_frame=self.last_wall)

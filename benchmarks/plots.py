"""Dependency-free SVG plots shared by the R6 reports."""
import math

colors=['#007672','#b4511c','#5940a0','#326995']
def plot(root,name,title,unit,labels,lines,log=False):
    """Categorical horizontal spacing. Use a numeric scale for time traces."""
    pic=['<svg xmlns="http://www.w3.org/2000/svg" width="860" height="368" viewBox="0 0 860 368">',
         '<rect width="100%" height="100%" fill="#fafbfc"/>',
         '<g font-family="DejaVu Sans,sans-serif" fill="#192d45" font-size="13">']
    def text(x,y,value,anchor='start',extra=''):
        pic.append(f'<text x="{x}" y="{y}" text-anchor="{anchor}" {extra}>{value}</text>')
    text(24,30,title,extra='font-size="18" font-weight="bold"')
    text(24,53,unit)
    vs=[v for _,line in lines for v in line]
    if log:
        low,high=math.floor(math.log10(min(vs))),math.ceil(math.log10(max(vs)))
        marks=list(range(low,high+1))
    else:
        low,high=0,max(vs)*1.06 or 1
        marks=[high*i/4 for i in range(5)]
    def y(v): return round(305-216*(v-low)/(high-low),1)
    numeric=isinstance(labels[0],float)
    def x(i):
        frac=(labels[i]-labels[0])/(labels[-1]-labels[0]) if numeric else i/(len(labels)-1)
        return round(94+707*frac,1)
    for t in marks:
        pic.append(f'<path d="M88 {y(t)}H822" stroke="#dce3eb"/>')
        text(80,y(t)+4,format(10**t if log else t,'.4g'),'end')
    for i,v in enumerate(labels):
        if not numeric or i%max(1,len(labels)//7)==0:
            text(x(i),329,round(v,1) if numeric else v,'middle')
    for k,(label,values) in enumerate(lines):
        color=colors[k]
        pts=[(x(i),y(math.log10(v) if log else v)) for i,v in enumerate(values)]
        path=' '.join(f'{a},{b}' for a,b in pts)
        pic.append(f'<polyline points="{path}" stroke="{color}" stroke-width="2.4" fill="none"/>')
        if not numeric:
            for a,b in pts:
                pic.append(f'<circle cx="{a}" cy="{b}" r="4" fill="{color}"/>')
        text(92+185*k,354,label,extra=f'fill="{color}" font-weight="bold"')
    pic.append('</g></svg>')
    (root/(name+'.svg')).write_text('\n'.join(pic)+'\n')


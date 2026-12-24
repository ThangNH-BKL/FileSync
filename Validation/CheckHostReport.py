from pathlib import Path
from zipfile import ZipFile
import csv, io, openpyxl
base=Path(__file__).resolve().parents[1]/'build/HostUi'
icons={'🟡':'FFF4C9','🟢':'DAF5E7','⚫':'EBEFF4','🔴':'FFE0E0','🟠':'FFE7CB'}
for name,n,groups in [('All',6,['A2:A5','A6:A7']),('Selected',3,['A2:A3']),('Escape',1,[])]:
    fn=base/(name+'.xlsx')
    with ZipFile(fn) as z:
        assert not z.testzip()
    sh=openpyxl.load_workbook(fn,data_only=False).active
    assert sh.title=='CLIENT HOST' and sh.max_column==16 and sh.max_row==n+1 and sh.freeze_panes=='C2'
    assert sorted(map(str,sh.merged_cells.ranges))==groups
    raw=(base/(name+'.csv')).read_bytes()
    assert raw.startswith(b'\xef\xbb\xbf')
    rows=list(csv.reader(io.StringIO(raw.decode('utf-8-sig'))))
    assert len(rows)==n+1 and all(len(row)==16 for row in rows)
    for i,line in enumerate(rows):
        for j,v in enumerate(line):
            cl=sh.cell(i+1,j+1)
            assert cl.data_type!='f'
            if i==0:
                assert cl.font.bold and cl.alignment.horizontal=='center' and v==v.upper()
            if j==0 and i:
                if cl.value:ip=cl.value
                assert v==ip
                continue
            if j==3 and i:
                assert cl.fill.fgColor.rgb[2:]==icons[v[0]]
                v='●'+v[1:]
            if i and j==2 and name=='Escape':assert v=="'=1+1";v=v[1:]
            if name=='Escape' and j==1 and i:
                # openpyxl leaves the escaped underscore intact in inline strings.
                assert cl.value==v.replace('_x0041_','_x005F_x0041_')
                continue
            assert v==('' if cl.value is None else str(cl.value)),(name,i,j,v,cl.value)
    print('PASS',name,n,'rows, merges, headers, cells, colors, formula protection, freeze and CSV')


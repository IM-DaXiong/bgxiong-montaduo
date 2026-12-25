import sqlite3,sys,tempfile,subprocess,pathlib
with tempfile.TemporaryDirectory() as d:
 p=pathlib.Path(d)/"proj"
 def cli(*args):
  return subprocess.run([sys.argv[1],args[0],p,*args[1:]],check=True,capture_output=True,timeout=15)
 cli("create","old","old")
 db=p/"project.montaduo"
 c=sqlite3.connect(db)
 c.executescript("alter table clip drop column picture_only;update project set schema_version=3;update schema_version set version=3;")
 c.close()
 cli('open')
 cli('open')
 old=list(p.glob('pre-v6-*.montaduo'))
 assert len(old)==1
 for f,v in [(db,6),(old[0],3)]:
  c=sqlite3.connect(f)
  assert c.execute('pragma quick_check').fetchone()[0]=='ok'
  assert c.execute('select schema_version from project').fetchone()[0]==v
  c.close()
 print('PASS migration v3 -> v6 and consistent backup')
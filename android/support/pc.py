import os,subprocess,sys
e=dict(os.environ); e['PKG_CONFIG_LIBDIR']=('/'+sys.argv[1][0].lower()+sys.argv[1][2:]) if sys.argv[1][1:2]==':' else sys.argv[1]; e.pop('PKG_CONFIG_PATH',None)
sys.exit(subprocess.run(['C:/devkitPro/msys2/usr/bin/pkg-config.exe','--static',*sys.argv[2:]],env=e).returncode)

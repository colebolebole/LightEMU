import sys,os; sys.path.insert(0,os.path.join(os.path.dirname(os.path.abspath(__file__)),'py'))
from mesonbuild.mesonmain import main
sys.exit(main())

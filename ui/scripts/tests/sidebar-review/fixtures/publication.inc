  const char* presentation = "";
  int pushes = 0;
  struct Snapshot {
    const char*& out;
    void Set(const char*,const char* value){out=value;}
  };
  void ReadFreshSnapshot(){
    presentation="";
    Snapshot snap{presentation};
    const auto* shell_view_=this;
    PRESENTATION_FIELD
  }
  struct Sink {
    ZanShellView* shell;
    void PushSnapshot(){++shell->pushes;shell->ReadFreshSnapshot();}
  } sink{this};
  Sink* invar_sidebar_=&sink;
  void SetFlyoutCornerRadii(int,int,void*){}
  void UpdateFlyoutShadowClip(void*){}
  PRESENTATION_SETTER

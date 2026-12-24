(function(){var r=document.documentElement,b=document.querySelector('.theme');
if(b)b.addEventListener('click',function(){var d=r.dataset.theme==='dark'||(!r.dataset.theme&&matchMedia('(prefers-color-scheme:dark)').matches),t=d?'light':'dark';r.dataset.theme=t;try{localStorage.setItem('theme',t)}catch(e){}});
document.querySelectorAll('[data-copy]').forEach(function(c){c.addEventListener('click',function(){var t=c.dataset.copy;if(t==='#'){t=c.closest('.term').querySelector('pre').innerText.split('\n').filter(function(l){return l&&l[0]!=='#'}).join('\n')}
var ok=function(){c.textContent='Copied';setTimeout(function(){c.textContent='Copy'},1600)};
if(navigator.clipboard)navigator.clipboard.writeText(t).then(ok,ok);else ok()})})})();

const viewer = document.getElementById("viewer");
const viewerImage = document.getElementById("viewer-image");
const viewerCaption = document.getElementById("viewer-caption");

for (const link of document.querySelectorAll(".gallery-link")) {
  link.addEventListener("click", event => {
    event.preventDefault();
    const image = link.querySelector("img");
    viewerImage.src = link.href;
    viewerImage.alt = image.alt;
    viewerCaption.textContent = link.dataset.caption || image.alt;
    viewer.showModal();
  });
}

viewer.addEventListener("click", event => {
  if (event.target === viewer) viewer.close();
});

viewer.addEventListener("close", () => {
  viewerImage.removeAttribute("src");
  viewerImage.alt = "";
  viewerCaption.textContent = "";
});
